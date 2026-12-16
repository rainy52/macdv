import CDVCore
import Foundation

struct USBDeviceItem: Equatable {
    let vid: UInt16
    let pid: UInt16
    let locationID: UInt32
    let vendor: String
    let product: String
    let hasVS: Bool
    let hasDV: Bool

    var displayName: String {
        let nameParts = [vendor, product].filter { !$0.isEmpty }.joined(separator: " ")
        let label = nameParts.isEmpty ? "USB Device" : nameParts
        let ids = String(format: "%04X:%04X", vid, pid)
        let tag = hasDV ? " [DV]" : (hasVS ? " [UVC-VS]" : "")
        return "\(label) (\(ids))\(tag)"
    }
}

struct CaptureStatus {
    var isRunning = false
    var framesOK: UInt64 = 0
    var framesWritten: UInt64 = 0
    var dropRing: UInt64 = 0
    var dropBadSize: UInt64 = 0
    var dropCorrupt: UInt64 = 0
    var dropOverflow: UInt64 = 0
    var ringFillPercent: Double = 0.0
    var standardText: String = "---"
    var aspectText: String = "---"
    var audioText: String = "---"
    var timecodeText: String = "--:--:--:--"
    var recDateTimeText: String = "----/--/-- --:--:--"
    var currentFileName: String = "—"
    var currentFileBytes: UInt64 = 0
    var filesCreated: UInt64 = 0
    var lastError: String?
}

enum CaptureEngineError: LocalizedError {
    case message(String)

    var errorDescription: String? {
        switch self {
        case .message(let text):
            return text
        }
    }
}

final class CaptureEngine {
    private let lock = NSLock()
    private var status = CaptureStatus()
    private var stopRequested = false
    private var previewEnabledFlag = true
    private var previewBusy = false
    private var consumerThread: Thread?
    private var stopSemaphore: DispatchSemaphore?
    private var createdFilePaths: [String] = []

    static func listDevices() -> [USBDeviceItem] {
        var raw = [cdv_usb_device_info_t](repeating: cdv_usb_device_info_t(), count: 64)
        let count = raw.withUnsafeMutableBufferPointer { buf -> Int32 in
            guard let base = buf.baseAddress else { return -1 }
            return cdv_usb_list(base, 64)
        }
        guard count > 0 else { return [] }

        return (0..<Int(count)).map { i in
            var d = raw[i]
            let vendor = withUnsafePointer(to: &d.vendor) {
                $0.withMemoryRebound(to: CChar.self, capacity: 128) { String(cString: $0) }
            }
            let product = withUnsafePointer(to: &d.product) {
                $0.withMemoryRebound(to: CChar.self, capacity: 128) { String(cString: $0) }
            }
            return USBDeviceItem(
                vid: d.vid,
                pid: d.pid,
                locationID: d.location_id,
                vendor: vendor,
                product: product,
                hasVS: d.has_vs,
                hasDV: d.has_dv
            )
        }
    }

    func currentStatus() -> CaptureStatus {
        lock.lock()
        defer { lock.unlock() }
        return status
    }

    func setPreviewEnabled(_ enabled: Bool) {
        lock.lock()
        previewEnabledFlag = enabled
        lock.unlock()
    }

    func drainCreatedFileURLs() -> [URL] {
        lock.lock()
        let paths = createdFilePaths
        createdFilePaths.removeAll()
        lock.unlock()
        return paths.map { URL(fileURLWithPath: $0) }
    }

    func start(
        locationID: UInt32,
        config: AppConfig,
        onPreviewFrame: @escaping (Data, Bool, Bool) -> Void,
        onUnexpectedStop: @escaping (String?) -> Void
    ) throws {
        lock.lock()
        if status.isRunning {
            lock.unlock()
            throw CaptureEngineError.message("Capture is already running.")
        }
        previewEnabledFlag = config.previewEnabled
        stopRequested = false
        previewBusy = false
        createdFilePaths.removeAll()
        status = CaptureStatus()
        lock.unlock()

        try FileManager.default.createDirectory(
            atPath: config.outputDir,
            withIntermediateDirectories: true,
            attributes: nil
        )

        var capOpts = cdv_capture_opts_t()
        capOpts.location_id = locationID
        capOpts.force_alt = -1
        capOpts.allow_seize = true
        capOpts.ring_capacity = 125
        capOpts.transfers_in_flight = 16
        capOpts.ms_per_transfer = 8
        capOpts.verbose = false

        var errBuf = [CChar](repeating: 0, count: 512)
        guard let cap = cdv_capture_open(&capOpts, &errBuf, errBuf.count) else {
            let rawErr = String(cString: errBuf)
            let msg = rawErr.isEmpty ? "Failed to open USB DV device." : rawErr
            if msg.contains("ExclusiveAccess") || msg.contains("0xe00002c5") || msg.contains("0xE00002C5") {
                throw CaptureEngineError.message(
                    "\(msg)\n\nClose FaceTime/Photo Booth/QuickTime/Zoom, or run in Terminal:\nsudo killall VDCAssistant AppleCameraAssistant UVCAssistant"
                )
            }
            throw CaptureEngineError.message(msg)
        }

        let sessionPtr: OpaquePointer? = config.outputDir.withCString { dirPtr in
            config.prefix.withCString { pfxPtr in
                var sopts = cdv_avi_session_opts_t()
                sopts.output_dir = dirPtr
                sopts.prefix = pfxPtr
                sopts.avi_type = (config.aviType == 1) ? CDV_AVI_TYPE1 : CDV_AVI_TYPE2
                sopts.discontinuity_sec = Int64(config.discontinuitySec)
                sopts.max_frames = config.maxFrames
                sopts.qt_compat = config.qtCompat
                return cdv_avi_session_create(&sopts)
            }
        }
        guard let session = sessionPtr else {
            cdv_capture_close(cap)
            throw CaptureEngineError.message("Cannot initialize AVI writer in '\(config.outputDir)'.")
        }

        if cdv_capture_start(cap) != 0 {
            _ = cdv_avi_session_close(session)
            cdv_capture_close(cap)
            throw CaptureEngineError.message("Failed to start isochronous USB capture.")
        }

        let sem = DispatchSemaphore(value: 0)
        lock.lock()
        status.isRunning = true
        stopSemaphore = sem
        lock.unlock()

        let thread = Thread { [weak self] in
            self?.consumerLoop(
                cap: cap,
                session: session,
                sem: sem,
                onPreviewFrame: onPreviewFrame,
                onUnexpectedStop: onUnexpectedStop
            )
        }
        thread.name = "macdv.consumer"
        thread.qualityOfService = .userInitiated

        lock.lock()
        consumerThread = thread
        lock.unlock()

        thread.start()
    }

    func stop() {
        lock.lock()
        let running = status.isRunning
        let sem = stopSemaphore
        stopRequested = true
        lock.unlock()

        if running, let sem = sem {
            sem.wait()
        }
    }

    private func consumerLoop(
        cap: OpaquePointer,
        session: OpaquePointer,
        sem: DispatchSemaphore,
        onPreviewFrame: @escaping (Data, Bool, Bool) -> Void,
        onUnexpectedStop: @escaping (String?) -> Void
    ) {
        let ring = cdv_capture_ring(cap)
        let stats = cdv_capture_stats(cap)
        let ringCap = Double(max(1, cdv_ring_capacity(ring)))

        var writtenCount: UInt64 = 0
        var lastInfo = cdv_dv_frame_info_t()
        var haveInfo = false
        var loopError: String?
        var wasStopRequested = false

        while true {
            lock.lock()
            let shouldStop = stopRequested
            let wantPreview = previewEnabledFlag
            lock.unlock()

            if shouldStop {
                wasStopRequested = true
                break
            }

            if let slot = cdv_ring_peek_read(ring), let bytesPtr = cdv_slot_data(slot) {
                let frameSize = Int(slot.pointee.size)
                var info = cdv_dv_frame_info_t()
                let prc = cdv_avi_session_push_frame(session, bytesPtr, frameSize, &info)

                if prc != 0 {
                    cdv_ring_release_read(ring)
                    loopError = "Error writing AVI frame (disk full or invalid DV frame)."
                    break
                }

                writtenCount += 1
                lastInfo = info
                haveInfo = true

                if wantPreview {
                    lock.lock()
                    let canDispatch = !previewBusy
                    if canDispatch {
                        previewBusy = true
                    }
                    lock.unlock()

                    if canDispatch {
                        let data = Data(bytes: bytesPtr, count: frameSize)
                        let isPAL = (info.standard == CDV_STD_PAL)
                        let is16x9 = (info.aspect == CDV_ASPECT_16_9)
                        DispatchQueue.main.async { [weak self] in
                            onPreviewFrame(data, isPAL, is16x9)
                            self?.lock.lock()
                            self?.previewBusy = false
                            self?.lock.unlock()
                        }
                    }
                }

                cdv_ring_release_read(ring)
                updateStatus(
                    stats: stats,
                    ring: ring,
                    ringCap: ringCap,
                    session: session,
                    written: writtenCount,
                    info: lastInfo
                )
                continue
            }

            updateStatus(
                stats: stats,
                ring: ring,
                ringCap: ringCap,
                session: session,
                written: writtenCount,
                info: haveInfo ? lastInfo : nil
            )
            usleep(2000)
        }

        cdv_capture_stop(cap)

        // Drain remaining frames after USB capture stops
        while let slot = cdv_ring_peek_read(ring) {
            if loopError == nil, let bytesPtr = cdv_slot_data(slot) {
                let frameSize = Int(slot.pointee.size)
                var info = cdv_dv_frame_info_t()
                let prc = cdv_avi_session_push_frame(session, bytesPtr, frameSize, &info)
                if prc == 0 {
                    writtenCount += 1
                    lastInfo = info
                    haveInfo = true
                }
            }
            cdv_ring_release_read(ring)
        }

        if cdv_avi_session_close(session) != 0 && loopError == nil {
            loopError = "Error closing AVI file."
        }
        updateFinalStatus(stats: stats, written: writtenCount, info: haveInfo ? lastInfo : nil, error: loopError)
        cdv_capture_close(cap)

        lock.lock()
        status.isRunning = false
        consumerThread = nil
        stopSemaphore = nil
        lock.unlock()

        sem.signal()

        if !wasStopRequested {
            let errText = loopError
            DispatchQueue.main.async {
                onUnexpectedStop(errText)
            }
        }
    }

    private func updateStatus(
        stats: UnsafePointer<cdv_stats_t>?,
        ring: OpaquePointer?,
        ringCap: Double,
        session: OpaquePointer,
        written: UInt64,
        info: cdv_dv_frame_info_t?
    ) {
        var next = CaptureStatus()
        next.isRunning = true
        next.framesWritten = written

        if let st = stats {
            var snap = cdv_stats_snapshot_t()
            cdv_stats_read(st, &snap)
            next.framesOK = snap.frames_ok
            next.dropRing = snap.drop_ring_full
            next.dropBadSize = snap.drop_bad_size
            next.dropCorrupt = snap.drop_corrupt
            next.dropOverflow = snap.drop_overflow
        }
        if let r = ring {
            next.ringFillPercent = 100.0 * Double(cdv_ring_fill(r)) / ringCap
        }
        if let pathPtr = cdv_avi_session_current_path(session) {
            let full = String(cString: pathPtr)
            next.currentFileName = full.isEmpty ? "—" : URL(fileURLWithPath: full).lastPathComponent
            if !full.isEmpty {
                lock.lock()
                if createdFilePaths.last != full {
                    createdFilePaths.append(full)
                }
                lock.unlock()
            }
        }
        next.currentFileBytes = cdv_avi_session_current_bytes(session)
        next.filesCreated = cdv_avi_session_files_created(session)

        if let fi = info {
            applyFrameInfo(fi, to: &next)
        }

        lock.lock()
        status = next
        lock.unlock()
    }

    private func updateFinalStatus(
        stats: UnsafePointer<cdv_stats_t>?,
        written: UInt64,
        info: cdv_dv_frame_info_t?,
        error: String?
    ) {
        lock.lock()
        var next = status
        next.isRunning = false
        next.framesWritten = written
        next.ringFillPercent = 0.0
        next.lastError = error
        if let st = stats {
            var snap = cdv_stats_snapshot_t()
            cdv_stats_read(st, &snap)
            next.framesOK = snap.frames_ok
            next.dropRing = snap.drop_ring_full
            next.dropBadSize = snap.drop_bad_size
            next.dropCorrupt = snap.drop_corrupt
            next.dropOverflow = snap.drop_overflow
        }
        if let fi = info {
            applyFrameInfo(fi, to: &next)
        }
        status = next
        lock.unlock()
    }

    private func applyFrameInfo(_ fi: cdv_dv_frame_info_t, to st: inout CaptureStatus) {
        st.standardText = (fi.standard == CDV_STD_PAL) ? "PAL" : ((fi.standard == CDV_STD_NTSC) ? "NTSC" : "---")
        st.aspectText = (fi.aspect == CDV_ASPECT_16_9) ? "16:9" : ((fi.aspect == CDV_ASPECT_4_3) ? "4:3" : "---")
        if fi.audio.sample_rate > 0 {
            st.audioText = "\(fi.audio.sample_rate / 1000) kHz \(fi.audio.quantization_bits)-bit"
        }
        if fi.timecode.valid {
            let sep = fi.timecode.drop_frame ? ";" : ":"
            st.timecodeText = String(
                format: "%02u:%02u:%02u%@%02u",
                fi.timecode.hours, fi.timecode.minutes, fi.timecode.seconds, sep, fi.timecode.frames
            )
        }
        if fi.rec_date.valid && fi.rec_time.valid {
            st.recDateTimeText = String(
                format: "%04u-%02u-%02u %02u:%02u:%02u",
                fi.rec_date.year, fi.rec_date.month, fi.rec_date.day,
                fi.rec_time.hours, fi.rec_time.minutes, fi.rec_time.seconds
            )
        }
    }
}
