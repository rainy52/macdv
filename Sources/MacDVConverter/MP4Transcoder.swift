import AVFoundation
import CDVCore
import CoreImage
import CoreMedia
import CoreVideo
import Foundation
import Metal
import VideoToolbox

public struct TranscodeProgress: Sendable {
    public let framesDone: UInt64
    public let totalFrames: UInt64
    public let fractionCompleted: Double
    public let speedMultiplier: Double
    public let etaSeconds: Double
}

public final class TranscodeControl: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    private var paused = false

    public init() {}

    public func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }

    public func pause() {
        lock.lock()
        paused = true
        lock.unlock()
    }

    public func resume() {
        lock.lock()
        paused = false
        lock.unlock()
    }

    public var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return cancelled
    }

    public var isPaused: Bool {
        lock.lock()
        defer { lock.unlock() }
        return paused
    }
}

public enum MP4TranscoderError: LocalizedError {
    case readerOpenFailed(String)
    case decoderInitFailed(OSStatus)
    case writerInitFailed(String)
    case writerFailed(String)
    case cancelled

    public var errorDescription: String? {
        switch self {
        case .readerOpenFailed(let p): return "Failed to open DV/AVI source: \(p)"
        case .decoderInitFailed(let s): return "VideoToolbox DV decoder init failed (status \(s))"
        case .writerInitFailed(let m): return "AVAssetWriter init failed: \(m)"
        case .writerFailed(let m): return "MP4 encoding failed: \(m)"
        case .cancelled: return "Conversion cancelled"
        }
    }
}

public enum MP4Transcoder {
    private static let registerDecodersOnce: Void = {
        VTRegisterProfessionalVideoWorkflowVideoDecoders()
    }()

    public static func transcode(
        inputURL: URL,
        outputURL: URL,
        info: MediaInfo,
        resolved: ResolvedSettings,
        control: TranscodeControl = TranscodeControl(),
        onProgress: ((TranscodeProgress) -> Void)? = nil
    ) throws {
        _ = registerDecodersOnce

        var probe = cdv_media_probe_t()
        guard let reader = inputURL.path.withCString({ cdv_media_reader_open($0, &probe) }) else {
            throw MP4TranscoderError.readerOpenFailed(inputURL.path)
        }
        defer { cdv_media_reader_close(reader) }

        let fm = FileManager.default
        let outDir = outputURL.deletingLastPathComponent()
        try fm.createDirectory(at: outDir, withIntermediateDirectories: true)

        let tempURL = outDir.appendingPathComponent(".\(outputURL.deletingPathExtension().lastPathComponent).tmp-\(UUID().uuidString.prefix(8)).mp4")
        try? fm.removeItem(at: tempURL)

        let writer: AVAssetWriter
        do {
            writer = try AVAssetWriter(outputURL: tempURL, fileType: .mp4)
        } catch {
            throw MP4TranscoderError.writerInitFailed(error.localizedDescription)
        }
        writer.shouldOptimizeForNetworkUse = true

        let codecType: AVVideoCodecType = (resolved.codec == .hevc) ? .hevc : .h264
        var compressionProps: [String: Any] = [
            AVVideoAverageBitRateKey: Int(resolved.videoBitrateMbps * 1_000_000.0),
            AVVideoExpectedSourceFrameRateKey: resolved.outputFPS,
            AVVideoMaxKeyFrameIntervalKey: max(1, Int((resolved.outputFPS * 2.0).rounded())),
        ]
        if resolved.codec == .h264 {
            compressionProps[AVVideoProfileLevelKey] = AVVideoProfileLevelH264HighAutoLevel
        }

        let videoSettings: [String: Any] = [
            AVVideoCodecKey: codecType,
            AVVideoWidthKey: resolved.outputWidth,
            AVVideoHeightKey: resolved.outputHeight,
            AVVideoCompressionPropertiesKey: compressionProps,
        ]
        let videoInput = AVAssetWriterInput(mediaType: .video, outputSettings: videoSettings)
        videoInput.expectsMediaDataInRealTime = false

        let poolAttrs: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA,
            kCVPixelBufferWidthKey as String: resolved.outputWidth,
            kCVPixelBufferHeightKey as String: resolved.outputHeight,
            kCVPixelBufferMetalCompatibilityKey as String: true,
        ]
        let adaptor = AVAssetWriterInputPixelBufferAdaptor(
            assetWriterInput: videoInput,
            sourcePixelBufferAttributes: poolAttrs
        )

        let audioSampleRate = info.audioSampleRate > 0 ? info.audioSampleRate : 48000
        let audioSettings: [String: Any] = [
            AVFormatIDKey: kAudioFormatMPEG4AAC,
            AVSampleRateKey: audioSampleRate,
            AVNumberOfChannelsKey: 2,
            AVEncoderBitRateKey: resolved.audioBitrateKbps * 1000,
        ]
        let audioInput = AVAssetWriterInput(mediaType: .audio, outputSettings: audioSettings)
        audioInput.expectsMediaDataInRealTime = false

        guard writer.canAdd(videoInput) else {
            throw MP4TranscoderError.writerInitFailed("Cannot add video input")
        }
        writer.add(videoInput)

        let hasAudio = writer.canAdd(audioInput)
        if hasAudio {
            writer.add(audioInput)
        }

        guard writer.startWriting() else {
            throw MP4TranscoderError.writerInitFailed(writer.error?.localizedDescription ?? "startWriting failed")
        }
        writer.startSession(atSourceTime: .zero)

        let cleanupFailure: () -> Void = {
            writer.cancelWriting()
            try? fm.removeItem(at: tempURL)
        }

        // VideoToolbox DV decoder + CoreImage Metal context
        let dvCodec: CMVideoCodecType = info.isPAL ? kCMVideoCodecType_DVCPAL : kCMVideoCodecType_DVCNTSC
        var formatDescOpt: CMVideoFormatDescription?
        let fmtStatus = CMVideoFormatDescriptionCreate(
            allocator: kCFAllocatorDefault,
            codecType: dvCodec,
            width: Int32(info.width),
            height: Int32(info.height),
            extensions: nil,
            formatDescriptionOut: &formatDescOpt
        )
        guard fmtStatus == noErr, let dvFormatDesc = formatDescOpt else {
            cleanupFailure()
            throw MP4TranscoderError.decoderInitFailed(fmtStatus)
        }

        let decAttrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
            kCVPixelBufferMetalCompatibilityKey: true,
        ]
        var sessionOpt: VTDecompressionSession?
        let decStatus = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: dvFormatDesc,
            decoderSpecification: nil,
            imageBufferAttributes: decAttrs as CFDictionary,
            outputCallback: nil,
            decompressionSessionOut: &sessionOpt
        )
        guard decStatus == noErr, let decSession = sessionOpt else {
            cleanupFailure()
            throw MP4TranscoderError.decoderInitFailed(decStatus)
        }
        defer { VTDecompressionSessionInvalidate(decSession) }

        let ciContext: CIContext = {
            if let mtl = MTLCreateSystemDefaultDevice() {
                return CIContext(mtlDevice: mtl, options: [.cacheIntermediates: false])
            }
            return CIContext(options: [.cacheIntermediates: false])
        }()
        let colorSpace = CGColorSpaceCreateDeviceRGB()

        // Audio format description (16-bit signed LE interleaved stereo)
        var asbd = AudioStreamBasicDescription(
            mSampleRate: Float64(audioSampleRate),
            mFormatID: kAudioFormatLinearPCM,
            mFormatFlags: kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
            mBytesPerPacket: 4,
            mFramesPerPacket: 1,
            mBytesPerFrame: 4,
            mChannelsPerFrame: 2,
            mBitsPerChannel: 16,
            mReserved: 0
        )
        var audioFmtOpt: CMAudioFormatDescription?
        CMAudioFormatDescriptionCreate(
            allocator: kCFAllocatorDefault,
            asbd: &asbd,
            layoutSize: 0,
            layout: nil,
            magicCookieSize: 0,
            magicCookie: nil,
            extensions: nil,
            formatDescriptionOut: &audioFmtOpt
        )

        let dvCap = Int(CDV_DV_FRAME_PAL)
        let pcmCap = 4096
        let dvBuf = UnsafeMutablePointer<UInt8>.allocate(capacity: dvCap)
        let pcmBuf = UnsafeMutablePointer<Int16>.allocate(capacity: pcmCap * 2)
        defer {
            dvBuf.deallocate()
            pcmBuf.deallocate()
        }

        let startTime = Date()
        var framesDone: UInt64 = 0
        var outVideoIndex: Int64 = 0
        var totalAudioSamples: Int64 = 0

        let isBob = (resolved.deinterlace == .bob)
        let videoTimescale: Int32 = info.isPAL ? (isBob ? 50 : 25) : (isBob ? 60000 : 30000)
        let videoStep: Int64 = info.isPAL ? 1 : 1001

        while true {
            while control.isPaused && !control.isCancelled {
                usleep(50_000)
            }
            if control.isCancelled {
                cleanupFailure()
                throw MP4TranscoderError.cancelled
            }

            var dvLen: Int = 0
            var pcmFrames: Int = 0
            var frameInfo = cdv_dv_frame_info_t()
            let rd = cdv_media_reader_next_frame(
                reader,
                dvBuf, dvCap, &dvLen,
                pcmBuf, pcmCap, &pcmFrames,
                &frameInfo
            )
            if rd < 0 {
                cleanupFailure()
                throw MP4TranscoderError.writerFailed("Corrupt DV/AVI stream at frame \(framesDone)")
            }
            if rd == 0 {
                break
            }

            try autoreleasepool {
                // Decode DV frame via VideoToolbox
                guard let decodedPB = decodeDVFrame(
                    session: decSession,
                    formatDesc: dvFormatDesc,
                    bytes: dvBuf,
                    length: dvLen
                ) else {
                    return
                }

                guard let pool = adaptor.pixelBufferPool else {
                    throw MP4TranscoderError.writerFailed("Missing AVAssetWriter pixel buffer pool")
                }

                let srcW = CVPixelBufferGetWidth(decodedPB)
                let srcH = CVPixelBufferGetHeight(decodedPB)
                CVPixelBufferLockBaseAddress(decodedPB, .readOnly)
                defer { CVPixelBufferUnlockBaseAddress(decodedPB, .readOnly) }

                let srcStride = CVPixelBufferGetBytesPerRow(decodedPB)
                guard let srcBase = CVPixelBufferGetBaseAddress(decodedPB) else { return }

                switch resolved.deinterlace {
                case .bob:
                    // MiniDV is Bottom-Field-First: emit Bottom Field, then Top Field
                    let fieldH = srcH / 2
                    let fields: [(UnsafeMutableRawPointer, CGFloat)] = [
                        (srcBase.advanced(by: srcStride), 0.25),
                        (srcBase, -0.25),
                    ]
                    for (fieldBase, yShift) in fields {
                        var fieldPBOpt: CVPixelBuffer?
                        let fStatus = CVPixelBufferCreateWithBytes(
                            kCFAllocatorDefault,
                            srcW,
                            fieldH,
                            kCVPixelFormatType_32BGRA,
                            fieldBase,
                            srcStride * 2,
                            nil,
                            nil,
                            nil,
                            &fieldPBOpt
                        )
                        guard fStatus == kCVReturnSuccess, let fieldPB = fieldPBOpt else { continue }
                        try appendScaledPixelBuffer(
                            sourcePB: fieldPB,
                            yShift: yShift,
                            outW: resolved.outputWidth,
                            outH: resolved.outputHeight,
                            ciContext: ciContext,
                            colorSpace: colorSpace,
                            pool: pool,
                            adaptor: adaptor,
                            videoInput: videoInput,
                            pts: CMTime(value: outVideoIndex * videoStep, timescale: videoTimescale),
                            control: control
                        )
                        outVideoIndex += 1
                    }

                case .standard:
                    let fieldH = srcH / 2
                    var fieldPBOpt: CVPixelBuffer?
                    let fStatus = CVPixelBufferCreateWithBytes(
                        kCFAllocatorDefault,
                        srcW,
                        fieldH,
                        kCVPixelFormatType_32BGRA,
                        srcBase.advanced(by: srcStride),
                        srcStride * 2,
                        nil,
                        nil,
                        nil,
                        &fieldPBOpt
                    )
                    if fStatus == kCVReturnSuccess, let fieldPB = fieldPBOpt {
                        try appendScaledPixelBuffer(
                            sourcePB: fieldPB,
                            yShift: 0.0,
                            outW: resolved.outputWidth,
                            outH: resolved.outputHeight,
                            ciContext: ciContext,
                            colorSpace: colorSpace,
                            pool: pool,
                            adaptor: adaptor,
                            videoInput: videoInput,
                            pts: CMTime(value: outVideoIndex * videoStep, timescale: videoTimescale),
                            control: control
                        )
                        outVideoIndex += 1
                    }

                case .off, .auto:
                    try appendScaledPixelBuffer(
                        sourcePB: decodedPB,
                        yShift: 0.0,
                        outW: resolved.outputWidth,
                        outH: resolved.outputHeight,
                        ciContext: ciContext,
                        colorSpace: colorSpace,
                        pool: pool,
                        adaptor: adaptor,
                        videoInput: videoInput,
                        pts: CMTime(value: outVideoIndex * videoStep, timescale: videoTimescale),
                        control: control
                    )
                    outVideoIndex += 1
                }

                // Append PCM audio chunk
                if hasAudio, let audioFmt = audioFmtOpt, pcmFrames > 0 {
                    try appendAudioPCM(
                        pcm: pcmBuf,
                        sampleFrames: pcmFrames,
                        sampleRate: audioSampleRate,
                        formatDesc: audioFmt,
                        audioInput: audioInput,
                        pts: CMTime(value: totalAudioSamples, timescale: Int32(audioSampleRate)),
                        control: control
                    )
                    totalAudioSamples += Int64(pcmFrames)
                }
            }

            framesDone += 1
            if let cb = onProgress {
                let total = max(framesDone, info.totalFrames)
                let frac = total > 0 ? min(1.0, Double(framesDone) / Double(total)) : 0.0
                let elapsed = max(0.001, Date().timeIntervalSince(startTime))
                let mediaDone = Double(framesDone) / info.baseFPS
                let speed = mediaDone / elapsed
                let remainingFrames = total > framesDone ? Double(total - framesDone) : 0.0
                let eta = speed > 0.01 ? (remainingFrames / info.baseFPS) / speed : 0.0
                cb(TranscodeProgress(
                    framesDone: framesDone,
                    totalFrames: total,
                    fractionCompleted: frac,
                    speedMultiplier: speed,
                    etaSeconds: eta
                ))
            }
        }

        if control.isCancelled {
            cleanupFailure()
            throw MP4TranscoderError.cancelled
        }

        videoInput.markAsFinished()
        if hasAudio {
            audioInput.markAsFinished()
        }

        let finishSem = DispatchSemaphore(value: 0)
        writer.finishWriting {
            finishSem.signal()
        }
        finishSem.wait()

        if writer.status != .completed {
            let errMsg = writer.error?.localizedDescription ?? "Unknown AVAssetWriter error"
            cleanupFailure()
            throw MP4TranscoderError.writerFailed(errMsg)
        }

        if fm.fileExists(atPath: outputURL.path) {
            try fm.removeItem(at: outputURL)
        }
        try fm.moveItem(at: tempURL, to: outputURL)
    }

    private static func decodeDVFrame(
        session: VTDecompressionSession,
        formatDesc: CMVideoFormatDescription,
        bytes: UnsafePointer<UInt8>,
        length: Int
    ) -> CVPixelBuffer? {
        var bbOpt: CMBlockBuffer?
        var st = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: nil,
            blockLength: length,
            blockAllocator: kCFAllocatorDefault,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: length,
            flags: 0,
            blockBufferOut: &bbOpt
        )
        guard st == kCMBlockBufferNoErr, let bb = bbOpt else { return nil }
        st = CMBlockBufferAssureBlockMemory(bb)
        guard st == kCMBlockBufferNoErr else { return nil }
        st = CMBlockBufferReplaceDataBytes(with: bytes, blockBuffer: bb, offsetIntoDestination: 0, dataLength: length)
        guard st == kCMBlockBufferNoErr else { return nil }

        var sbOpt: CMSampleBuffer?
        var sz = length
        let sbSt = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: bb,
            formatDescription: formatDesc,
            sampleCount: 1,
            sampleTimingEntryCount: 0,
            sampleTimingArray: nil,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sz,
            sampleBufferOut: &sbOpt
        )
        guard sbSt == noErr, let sb = sbOpt else { return nil }

        var decoded: CVPixelBuffer?
        var infoFlags = VTDecodeInfoFlags()
        let decSt = VTDecompressionSessionDecodeFrame(
            session,
            sampleBuffer: sb,
            flags: [],
            infoFlagsOut: &infoFlags
        ) { status, _, imageBuffer, _, _ in
            if status == noErr, let pb = imageBuffer {
                decoded = pb
            }
        }
        guard decSt == noErr else { return nil }
        return decoded
    }

    private static func appendScaledPixelBuffer(
        sourcePB: CVPixelBuffer,
        yShift: CGFloat,
        outW: Int,
        outH: Int,
        ciContext: CIContext,
        colorSpace: CGColorSpace,
        pool: CVPixelBufferPool,
        adaptor: AVAssetWriterInputPixelBufferAdaptor,
        videoInput: AVAssetWriterInput,
        pts: CMTime,
        control: TranscodeControl
    ) throws {
        while !videoInput.isReadyForMoreMediaData {
            if control.isCancelled {
                throw MP4TranscoderError.cancelled
            }
            usleep(1000)
        }

        var dstOpt: CVPixelBuffer?
        let pSt = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &dstOpt)
        guard pSt == kCVReturnSuccess, let dstPB = dstOpt else {
            throw MP4TranscoderError.writerFailed("Failed to allocate pixel buffer from pool")
        }

        let srcW = CVPixelBufferGetWidth(sourcePB)
        let srcH = CVPixelBufferGetHeight(sourcePB)
        let targetRect = CGRect(x: 0, y: 0, width: outW, height: outH)

        var img = CIImage(cvPixelBuffer: sourcePB)
        if yShift != 0 {
            let extent = CGRect(x: 0, y: 0, width: srcW, height: srcH)
            img = img.clamped(to: extent)
                .transformed(by: CGAffineTransform(translationX: 0, y: yShift))
                .cropped(to: extent)
        }
        if srcW != outW || srcH != outH {
            let sx = CGFloat(outW) / CGFloat(srcW)
            let sy = CGFloat(outH) / CGFloat(srcH)
            img = img.clampedToExtent()
                .transformed(by: CGAffineTransform(scaleX: sx, y: sy))
                .cropped(to: targetRect)
        }

        ciContext.render(img, to: dstPB, bounds: targetRect, colorSpace: colorSpace)

        if !adaptor.append(dstPB, withPresentationTime: pts) {
            throw MP4TranscoderError.writerFailed("Failed to append video frame")
        }
    }

    private static func appendAudioPCM(
        pcm: UnsafePointer<Int16>,
        sampleFrames: Int,
        sampleRate: Int,
        formatDesc: CMAudioFormatDescription,
        audioInput: AVAssetWriterInput,
        pts: CMTime,
        control: TranscodeControl
    ) throws {
        while !audioInput.isReadyForMoreMediaData {
            if control.isCancelled {
                throw MP4TranscoderError.cancelled
            }
            usleep(1000)
        }

        let byteCount = sampleFrames * 4
        var bbOpt: CMBlockBuffer?
        var st = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: nil,
            blockLength: byteCount,
            blockAllocator: kCFAllocatorDefault,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: byteCount,
            flags: 0,
            blockBufferOut: &bbOpt
        )
        guard st == kCMBlockBufferNoErr, let bb = bbOpt else { return }
        st = CMBlockBufferAssureBlockMemory(bb)
        guard st == kCMBlockBufferNoErr else { return }
        st = CMBlockBufferReplaceDataBytes(with: pcm, blockBuffer: bb, offsetIntoDestination: 0, dataLength: byteCount)
        guard st == kCMBlockBufferNoErr else { return }

        var sbOpt: CMSampleBuffer?
        let sbSt = CMAudioSampleBufferCreateReadyWithPacketDescriptions(
            allocator: kCFAllocatorDefault,
            dataBuffer: bb,
            formatDescription: formatDesc,
            sampleCount: sampleFrames,
            presentationTimeStamp: pts,
            packetDescriptions: nil,
            sampleBufferOut: &sbOpt
        )
        guard sbSt == noErr, let sb = sbOpt else { return }
        if !audioInput.append(sb) {
            throw MP4TranscoderError.writerFailed("Failed to append audio buffer")
        }
    }
}
