import AVFoundation
import CDVCore
import CoreMedia
import Foundation
import MacDVConverter
import Testing

private func toBCD(_ v: Int) -> UInt8 {
    UInt8(((v / 10) << 4) | (v % 10))
}

private let s4Unshuffle625: [[Int]] = [
    [0, 18, 36, 13, 31, 49, 8, 26, 44],
    [3, 21, 39, 16, 34, 52, 11, 29, 47],
    [6, 24, 42, 1, 19, 37, 14, 32, 50],
    [9, 27, 45, 4, 22, 40, 17, 35, 53],
    [12, 30, 48, 7, 25, 43, 2, 20, 38],
    [15, 33, 51, 10, 28, 46, 5, 23, 41],
]

private func makeStage4DVFrame(
    isPAL: Bool,
    is16x9: Bool,
    interlaced: Bool = true,
    frameIdx: Int = 0
) -> [UInt8] {
    let frameSize = isPAL ? Int(CDV_DV_FRAME_PAL) : Int(CDV_DV_FRAME_NTSC)
    let numSeq = isPAL ? 12 : 10
    var buf = [UInt8](repeating: 0, count: frameSize)

    buf[0] = 0x1F
    buf[1] = 0x07
    buf[2] = 0x00
    buf[3] = isPAL ? 0x80 : 0x00

    let sampleCount = isPAL ? 1920 : 1600
    var pcm = [Int16](repeating: 0, count: sampleCount * 2)
    for i in 0..<sampleCount {
        let t = Double(frameIdx * sampleCount + i) / 48000.0
        let v = Int16(sin(2.0 * .pi * 440.0 * t) * 12000.0)
        pcm[i * 2 + 0] = v
        pcm[i * 2 + 1] = v
    }

    for d in 0..<numSeq {
        let seqOff = d * 12000

        // Subcode pack 0x13
        let scOff = seqOff + 1 * 80 + 3 + 3
        buf[scOff + 0] = 0x13
        buf[scOff + 1] = toBCD(frameIdx % 25)
        buf[scOff + 2] = toBCD(10)
        buf[scOff + 3] = toBCD(0)
        buf[scOff + 4] = toBCD(0)

        // VAUX block 3
        let vauxOff = seqOff + 3 * 80 + 3
        buf[vauxOff + 0] = 0x60
        buf[vauxOff + 1] = 0xFF
        buf[vauxOff + 2] = 0xFF
        buf[vauxOff + 3] = isPAL ? 0x20 : 0x00
        buf[vauxOff + 4] = 0xFF

        buf[vauxOff + 5 + 0] = 0x61
        buf[vauxOff + 5 + 1] = 0xFF
        buf[vauxOff + 5 + 2] = is16x9 ? 0x07 : 0x00
        buf[vauxOff + 5 + 3] = interlaced ? 0x10 : 0x00 // IL bit 4
        buf[vauxOff + 5 + 4] = 0xFF

        buf[vauxOff + 10 + 0] = 0x62
        buf[vauxOff + 10 + 1] = 0xFF
        buf[vauxOff + 10 + 2] = toBCD(19)
        buf[vauxOff + 10 + 3] = toBCD(8)
        buf[vauxOff + 10 + 4] = toBCD(25)

        buf[vauxOff + 15 + 0] = 0x63
        buf[vauxOff + 15 + 1] = 0xFF
        buf[vauxOff + 15 + 2] = toBCD(0)
        buf[vauxOff + 15 + 3] = toBCD(0)
        buf[vauxOff + 15 + 4] = toBCD(12)

        let nHalf = numSeq / 2
        let stride = isPAL ? 54 : 45
        let afSize: UInt8 = isPAL ? 24 : 20

        for b in 0..<9 {
            let blkOff = seqOff + (6 + 16 * b) * 80
            if b % 2 == 0 {
                buf[blkOff + 3] = 0x50
                buf[blkOff + 4] = 0x80 | afSize
                buf[blkOff + 5] = 0x00
                buf[blkOff + 6] = isPAL ? 0x20 : 0x00
                buf[blkOff + 7] = 0x00 // 48kHz 16-bit
            } else {
                buf[blkOff + 3] = 0x51
                buf[blkOff + 4] = 0x33
                buf[blkOff + 5] = 0xCF
                buf[blkOff + 6] = 0xA0
                buf[blkOff + 7] = 0xFF
            }

            if isPAL {
                let ds = d % nHalf
                let base = s4Unshuffle625[ds][b]
                let ch = (d < nHalf) ? 0 : 1
                let payloadOff = blkOff + 8
                for k in 0..<36 {
                    let idx = base + k * stride
                    if idx < sampleCount {
                        let s = UInt16(bitPattern: pcm[idx * 2 + ch])
                        buf[payloadOff + 2 * k] = UInt8((s >> 8) & 0xFF)
                        buf[payloadOff + 2 * k + 1] = UInt8(s & 0xFF)
                    }
                }
            }
        }
    }

    return buf
}

@Test
func testMediaAnalyzerAutoAndManualOverrides() throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-s4-analyze-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let cases: [(name: String, pal: Bool, widescreen: Bool, inter: Bool, expW: Int, expH: Int)] = [
        ("pal43.dv", true, false, true, 768, 576),
        ("pal169.dv", true, true, true, 1024, 576),
        ("ntsc43.dv", false, false, true, 640, 480),
        ("ntsc169.dv", false, true, true, 854, 480),
        ("pal_prog.dv", true, true, false, 1024, 576),
    ]

    for c in cases {
        let u = tmpDir.appendingPathComponent(c.name)
        let f = makeStage4DVFrame(isPAL: c.pal, is16x9: c.widescreen, interlaced: c.inter)
        try Data(f).write(to: u)

        let info = try MediaAnalyzer.analyze(url: u)
        #expect(info.isPAL == c.pal)
        #expect(info.is16x9 == c.widescreen)
        #expect(info.isInterlaced == c.inter)
        #expect(info.totalFrames == 1)

        let autoRes = MediaAnalyzer.resolve(settings: ConversionSettings(), for: info)
        #expect(autoRes.outputWidth == c.expW)
        #expect(autoRes.outputHeight == c.expH)
        #expect(autoRes.deinterlace == (c.inter ? .bob : .off))
        #expect(autoRes.deinterlaceIsAuto)
        #expect(autoRes.aspectIsAuto)
        #expect(autoRes.codecIsAuto)
        #expect(autoRes.bitrateIsAuto)

        // Manual overrides
        let manual = ConversionSettings(
            deinterlace: .standard,
            codec: .h264,
            aspect: .original,
            videoBitrateMbps: 15.5,
            audioBitrateKbps: 256
        )
        let manRes = MediaAnalyzer.resolve(settings: manual, for: info)
        #expect(manRes.deinterlace == .standard)
        #expect(!manRes.deinterlaceIsAuto)
        #expect(manRes.codec == .h264)
        #expect(!manRes.codecIsAuto)
        #expect(manRes.outputWidth == 720)
        #expect(manRes.outputHeight == (c.pal ? 576 : 480))
        #expect(manRes.videoBitrateMbps == 15.5)
        #expect(!manRes.bitrateIsAuto)
        #expect(manRes.audioBitrateKbps == 256)
    }
}

@Test
func testPresetManagerPersistence() throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-s4-presets-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let jsonURL = tmpDir.appendingPathComponent("presets.json")
    let pm = PresetManager(storageURL: jsonURL)
    #expect(pm.allPresets.count == 4)
    #expect(pm.preset(named: "Auto (Smart Recommended)")?.isBuiltIn == true)

    let custom = ConversionSettings(
        deinterlace: .standard,
        codec: .h264,
        aspect: .force16x9,
        videoBitrateMbps: 12.5,
        audioBitrateKbps: 256
    )
    try pm.saveUserPreset(name: "My Archive Preset", settings: custom)
    #expect(FileManager.default.fileExists(atPath: jsonURL.path))

    let pmReloaded = PresetManager(storageURL: jsonURL)
    let loaded = pmReloaded.preset(named: "My Archive Preset")
    #expect(loaded != nil)
    #expect(loaded?.isBuiltIn == false)
    #expect(loaded?.settings == custom)

    try pmReloaded.renameUserPreset(from: "My Archive Preset", to: "Renamed Preset")
    #expect(pmReloaded.preset(named: "My Archive Preset") == nil)
    #expect(pmReloaded.preset(named: "Renamed Preset")?.settings == custom)

    // Built-in preset cannot be deleted
    #expect(throws: PresetError.self) {
        try pmReloaded.deleteUserPreset(named: "Universal Compatibility (H.264)")
    }

    try pmReloaded.deleteUserPreset(named: "Renamed Preset")
    let pmFinal = PresetManager(storageURL: jsonURL)
    #expect(pmFinal.allPresets.count == 4)
}

@Test
func testRecursiveBatchConversionAndMP4Verification() async throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-s4-batch-\(UUID().uuidString)")
    let inRoot = tmpDir.appendingPathComponent("input")
    let subA = inRoot.appendingPathComponent("subA")
    let nested = subA.appendingPathComponent("nested")
    let subB = inRoot.appendingPathComponent("subB")
    let outRoot = tmpDir.appendingPathComponent("output")

    try FileManager.default.createDirectory(at: nested, withIntermediateDirectories: true)
    try FileManager.default.createDirectory(at: subB, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    // 1. Create subA/clip1.avi (10 frames PAL 16:9)
    let aviURL = subA.appendingPathComponent("clip1.avi")
    let first169 = makeStage4DVFrame(isPAL: true, is16x9: true, interlaced: true, frameIdx: 0)
    var info169 = cdv_dv_frame_info_t()
    _ = first169.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, first169.count, &info169)
    }
    guard let w = cdv_avi_open(aviURL.path, CDV_AVI_TYPE2, &info169, 0) else {
        Issue.record("Failed to open test AVI")
        return
    }
    var pcmScratch = [Int16](repeating: 0, count: 2048 * 2)
    for idx in 0..<10 {
        let f = makeStage4DVFrame(isPAL: true, is16x9: true, interlaced: true, frameIdx: idx)
        var fi = cdv_dv_frame_info_t()
        var pcmCount = 0
        let rc = f.withUnsafeBytes { fraw in
            let fptr = fraw.bindMemory(to: UInt8.self).baseAddress
            _ = cdv_dv_parse_frame(fptr, f.count, &fi)
            return pcmScratch.withUnsafeMutableBufferPointer { pbuf in
                _ = cdv_dv_extract_audio(fptr, f.count, &fi, pbuf.baseAddress, 2048, &pcmCount)
                return cdv_avi_write_frame(w, fptr, f.count, pbuf.baseAddress, pcmCount)
            }
        }
        #expect(rc == 0)
    }
    #expect(cdv_avi_close(w) == 0)

    // 2. Create subA/nested/clip2.dv (10 frames PAL 4:3)
    let dvURL = nested.appendingPathComponent("clip2.dv")
    var dvData = Data()
    for idx in 0..<10 {
        dvData.append(contentsOf: makeStage4DVFrame(isPAL: true, is16x9: false, interlaced: true, frameIdx: idx))
    }
    try dvData.write(to: dvURL)

    // 3. Create ignored files: subB/notes.txt and .hidden.avi
    try Data("hello".utf8).write(to: subB.appendingPathComponent("notes.txt"))
    try Data(first169).write(to: subB.appendingPathComponent(".hidden.avi"))

    // 4. Scan recursively with mirrorTree
    let scanned = FolderScanner.scan(
        inputs: [inRoot],
        recursive: true,
        destination: .mirrorTree(outRoot),
        conflictPolicy: .overwrite
    )
    #expect(scanned.count == 2)
    #expect(scanned.map(\.relativeSubpath).sorted() == ["subA/clip1.avi", "subA/nested/clip2.dv"])

    let queue = BatchConversionQueue()
    let added = queue.addScannedFiles(scanned)
    #expect(added == 2)

    let finishedJobs: [ConversionJob] = await withCheckedContinuation { cont in
        queue.start(
            settings: ConversionSettings(),
            onUpdate: { _ in },
            onFinished: { prog in
                cont.resume(returning: prog.jobs)
            }
        )
    }

    #expect(finishedJobs.count == 2)
    for j in finishedJobs {
        #expect(j.status == .completed)
    }

    let mp4_1 = outRoot.appendingPathComponent("subA/clip1.mp4")
    let mp4_2 = outRoot.appendingPathComponent("subA/nested/clip2.mp4")
    #expect(FileManager.default.fileExists(atPath: mp4_1.path))
    #expect(FileManager.default.fileExists(atPath: mp4_2.path))

    // 5. Verify both MP4 outputs via AVURLAsset
    for (url, expectedW) in [(mp4_1, 1024.0), (mp4_2, 768.0)] {
        let asset = AVURLAsset(url: url)
        let playable = try await asset.load(.isPlayable)
        let dur = try await asset.load(.duration)
        let tracks = try await asset.load(.tracks)
        #expect(playable == true)
        #expect(dur.seconds > 0.3)
        #expect(tracks.count == 2)

        let vTrack = tracks.first { $0.mediaType == .video }
        let aTrack = tracks.first { $0.mediaType == .audio }
        #expect(vTrack != nil)
        #expect(aTrack != nil)

        if let vt = vTrack {
            let size = try await vt.load(.naturalSize)
            let fps = try await vt.load(.nominalFrameRate)
            let fmts = try await vt.load(.formatDescriptions)
            #expect(abs(size.width - expectedW) < 0.5)
            #expect(abs(size.height - 576.0) < 0.5)
            #expect(fps >= 49.0 && fps <= 51.0)
            if let f = fmts.first {
                let sub = CMFormatDescriptionGetMediaSubType(f)
                #expect(sub == kCMVideoCodecType_HEVC || sub == kCMVideoCodecType_H264)
                let dims = CMVideoFormatDescriptionGetDimensions(f)
                #expect(dims.width == Int32(expectedW))
                #expect(dims.height == 576)
            }
        }
        if let at = aTrack {
            let fmts = try await at.load(.formatDescriptions)
            if let f = fmts.first {
                let sub = CMFormatDescriptionGetMediaSubType(f)
                #expect(sub == kAudioFormatMPEG4AAC)
                if let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(f) {
                    #expect(asbd.pointee.mSampleRate == 48000.0)
                    #expect(asbd.pointee.mChannelsPerFrame == 2)
                }
            }
        }
    }
}
