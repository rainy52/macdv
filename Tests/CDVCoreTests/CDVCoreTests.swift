import AVFoundation
import CDVCore
import Foundation
import Testing

private let unshuffle525: [[Int]] = [
    [0, 15, 30, 10, 25, 40, 5, 20, 35],
    [3, 18, 33, 13, 28, 43, 8, 23, 38],
    [6, 21, 36, 1, 16, 31, 11, 26, 41],
    [9, 24, 39, 4, 19, 34, 14, 29, 44],
    [12, 27, 42, 7, 22, 37, 2, 17, 32],
]

private let unshuffle625: [[Int]] = [
    [0, 18, 36, 13, 31, 49, 8, 26, 44],
    [3, 21, 39, 16, 34, 52, 11, 29, 47],
    [6, 24, 42, 1, 19, 37, 14, 32, 50],
    [9, 27, 45, 4, 22, 40, 17, 35, 53],
    [12, 30, 48, 7, 25, 43, 2, 20, 38],
    [15, 33, 51, 10, 28, 46, 5, 23, 41],
]

private func toBCD(_ v: Int) -> UInt8 {
    UInt8(((v / 10) << 4) | (v % 10))
}

private func encode12BitNonlinear(_ sample: Int16) -> UInt16 {
    let s = Int(sample)
    if s >= 0 {
        if s < 512 {
            return UInt16(s)
        } else if s < 1024 {
            return UInt16(0x0100 + (s >> 1))
        } else if s < 2048 {
            return UInt16(0x0200 + (s >> 2))
        } else if s < 4096 {
            return UInt16(0x0300 + (s >> 3))
        } else if s < 8192 {
            return UInt16(0x0400 + (s >> 4))
        } else if s < 16384 {
            return UInt16(0x0500 + (s >> 5))
        } else {
            return UInt16(min(0x07FF, 0x0600 + (s >> 6)))
        }
    } else {
        if s >= -512 {
            return UInt16(bitPattern: Int16(s)) & 0x0FFF
        } else if s >= -1024 {
            return UInt16(bitPattern: Int16(((s + 1) >> 1) - 256)) & 0x0FFF
        } else if s >= -2048 {
            return UInt16(bitPattern: Int16(((s + 1) >> 2) - 512)) & 0x0FFF
        } else if s >= -4096 {
            return UInt16(bitPattern: Int16(((s + 1) >> 3) - 768)) & 0x0FFF
        } else if s >= -8192 {
            return UInt16(bitPattern: Int16(((s + 1) >> 4) - 1024)) & 0x0FFF
        } else if s >= -16384 {
            return UInt16(bitPattern: Int16(((s + 1) >> 5) - 1280)) & 0x0FFF
        } else {
            return UInt16(bitPattern: Int16(max(-2047, ((s + 1) >> 6) - 1536))) & 0x0FFF
        }
    }
}

private func makeSyntheticDVFrame(
    isPAL: Bool,
    is16x9: Bool,
    tc: (Int, Int, Int, Int),
    recDate: (Int, Int, Int),
    recTime: (Int, Int, Int),
    is12Bit32k: Bool = false,
    pcmStereo: [Int16] = []
) -> [UInt8] {
    let frameSize = isPAL ? Int(CDV_DV_FRAME_PAL) : Int(CDV_DV_FRAME_NTSC)
    let numSeq = isPAL ? 12 : 10
    var buf = [UInt8](repeating: 0, count: frameSize)

    // Header DIF block 0
    buf[0] = 0x1F
    buf[1] = 0x07
    buf[2] = 0x00
    buf[3] = isPAL ? 0x80 : 0x00

    for d in 0..<numSeq {
        let seqOff = d * 12000

        // Subcode block 1: pack 0x13 (Timecode) at ssyb 0
        let scOff = seqOff + 1 * 80 + 3 + 3
        buf[scOff + 0] = 0x13
        buf[scOff + 1] = toBCD(tc.3)
        buf[scOff + 2] = toBCD(tc.2)
        buf[scOff + 3] = toBCD(tc.1)
        buf[scOff + 4] = toBCD(tc.0)

        // VAUX block 3
        let vauxOff = seqOff + 3 * 80 + 3
        // Pack 0x60 (VS)
        buf[vauxOff + 0] = 0x60
        buf[vauxOff + 1] = 0xFF
        buf[vauxOff + 2] = 0xFF
        buf[vauxOff + 3] = isPAL ? 0x20 : 0x00
        buf[vauxOff + 4] = 0xFF

        // Pack 0x61 (VSC): DISP = 7 (16:9) or 0 (4:3)
        buf[vauxOff + 5 + 0] = 0x61
        buf[vauxOff + 5 + 1] = 0xFF
        buf[vauxOff + 5 + 2] = is16x9 ? 0x07 : 0x00
        buf[vauxOff + 5 + 3] = 0xFF
        buf[vauxOff + 5 + 4] = 0xFF

        // Pack 0x62 (RecDate)
        buf[vauxOff + 10 + 0] = 0x62
        buf[vauxOff + 10 + 1] = 0xFF
        buf[vauxOff + 10 + 2] = toBCD(recDate.2)
        buf[vauxOff + 10 + 3] = toBCD(recDate.1)
        buf[vauxOff + 10 + 4] = toBCD(recDate.0 % 100)

        // Pack 0x63 (RecTime)
        buf[vauxOff + 15 + 0] = 0x63
        buf[vauxOff + 15 + 1] = 0xFF
        buf[vauxOff + 15 + 2] = toBCD(recTime.2)
        buf[vauxOff + 15 + 3] = toBCD(recTime.1)
        buf[vauxOff + 15 + 4] = toBCD(recTime.0)

        // Audio blocks (AAUX 0x50 + 0x51 + shuffled samples)
        let nHalf = numSeq / 2
        let stride = isPAL ? 54 : 45
        let afSize: UInt8 = is12Bit32k ? (isPAL ? 16 : 14) : (isPAL ? 24 : 20)
        let smpField: UInt8 = is12Bit32k ? (0x02 << 3) : (0x00 << 3)
        let quField: UInt8 = is12Bit32k ? 0x01 : 0x00
        let sampleCount = pcmStereo.count / 2

        for b in 0..<9 {
            let blkOff = seqOff + (6 + 16 * b) * 80
            // AAUX pack
            if b % 2 == 0 {
                buf[blkOff + 3] = 0x50
                buf[blkOff + 4] = 0x80 | afSize
                buf[blkOff + 5] = 0x00
                buf[blkOff + 6] = isPAL ? 0x20 : 0x00
                buf[blkOff + 7] = smpField | quField
            } else {
                buf[blkOff + 3] = 0x51
                buf[blkOff + 4] = 0x33
                buf[blkOff + 5] = 0xCF
                buf[blkOff + 6] = 0xA0
                buf[blkOff + 7] = 0xFF
            }

            let ds = d % nHalf
            let base = isPAL ? unshuffle625[ds][b] : unshuffle525[ds][b]
            let payloadOff = blkOff + 8

            if !is12Bit32k {
                let ch = (d < nHalf) ? 0 : 1
                for k in 0..<36 {
                    let idx = base + k * stride
                    if idx < sampleCount {
                        let s = UInt16(bitPattern: pcmStereo[idx * 2 + ch])
                        buf[payloadOff + 2 * k] = UInt8((s >> 8) & 0xFF)
                        buf[payloadOff + 2 * k + 1] = UInt8(s & 0xFF)
                    }
                }
            } else if d < nHalf {
                for k in 0..<24 {
                    let idx = base + k * stride
                    if idx < sampleCount {
                        let a = encode12BitNonlinear(pcmStereo[idx * 2 + 0])
                        let b12 = encode12BitNonlinear(pcmStereo[idx * 2 + 1])
                        buf[payloadOff + 3 * k + 0] = UInt8((a >> 4) & 0xFF)
                        buf[payloadOff + 3 * k + 1] = UInt8((b12 >> 4) & 0xFF)
                        buf[payloadOff + 3 * k + 2] = UInt8(((a & 0x0F) << 4) | (b12 & 0x0F))
                    }
                }
            }
        }
    }

    return buf
}

private func readLE16(_ data: Data, _ off: Int) -> UInt16 {
    UInt16(data[off]) | (UInt16(data[off + 1]) << 8)
}

private func readLE32(_ data: Data, _ off: Int) -> UInt32 {
    UInt32(data[off]) |
    (UInt32(data[off + 1]) << 8) |
    (UInt32(data[off + 2]) << 16) |
    (UInt32(data[off + 3]) << 24)
}

private func readLE64(_ data: Data, _ off: Int) -> UInt64 {
    UInt64(readLE32(data, off)) | (UInt64(readLE32(data, off + 4)) << 32)
}

private func readFourCC(_ data: Data, _ off: Int) -> String {
    String(decoding: data[off..<(off + 4)], as: UTF8.self)
}

@Test
func testPALParserAnd16BitAudioUnshuffle() throws {
    let samples = 1920
    var expectedPCM = [Int16](repeating: 0, count: samples * 2)
    for i in 0..<samples {
        let t = Double(i) / 48000.0
        expectedPCM[i * 2 + 0] = Int16(sin(2.0 * .pi * 440.0 * t) * 20000.0)
        expectedPCM[i * 2 + 1] = Int16(sin(2.0 * .pi * 880.0 * t) * 18000.0)
    }

    let frame = makeSyntheticDVFrame(
        isPAL: true,
        is16x9: true,
        tc: (1, 23, 45, 12),
        recDate: (2025, 8, 19),
        recTime: (14, 35, 9),
        is12Bit32k: false,
        pcmStereo: expectedPCM
    )

    var info = cdv_dv_frame_info_t()
    let prc = frame.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, frame.count, &info)
    }
    #expect(prc == 0)
    #expect(info.standard == CDV_STD_PAL)
    #expect(info.aspect == CDV_ASPECT_16_9)
    #expect(info.width == 720)
    #expect(info.height == 576)

    #expect(info.timecode.valid)
    #expect(info.timecode.hours == 1)
    #expect(info.timecode.minutes == 23)
    #expect(info.timecode.seconds == 45)
    #expect(info.timecode.frames == 12)

    #expect(info.rec_date.valid)
    #expect(info.rec_date.year == 2025)
    #expect(info.rec_date.month == 8)
    #expect(info.rec_date.day == 19)

    #expect(info.rec_time.valid)
    #expect(info.rec_time.hours == 14)
    #expect(info.rec_time.minutes == 35)
    #expect(info.rec_time.seconds == 9)

    #expect(info.audio.valid)
    #expect(info.audio.sample_rate == 48000)
    #expect(info.audio.quantization_bits == 16)
    #expect(info.audio.samples_per_frame == 1920)

    var outPCM = [Int16](repeating: 0, count: samples * 2)
    var outCount: Int = 0
    let arc = frame.withUnsafeBytes { raw in
        outPCM.withUnsafeMutableBufferPointer { pcmPtr in
            cdv_dv_extract_audio(
                raw.bindMemory(to: UInt8.self).baseAddress,
                frame.count,
                &info,
                pcmPtr.baseAddress,
                samples,
                &outCount
            )
        }
    }
    #expect(arc == 0)
    #expect(outCount == samples)
    #expect(outPCM == expectedPCM)
}

@Test
func testNTSCParserAnd12BitNonlinearAudio() throws {
    let samples = 1067
    var expectedPCM = [Int16](repeating: 0, count: samples * 2)
    for i in 0..<samples {
        let t = Double(i) / 32000.0
        expectedPCM[i * 2 + 0] = Int16(sin(2.0 * .pi * 330.0 * t) * 24000.0)
        expectedPCM[i * 2 + 1] = Int16(cos(2.0 * .pi * 660.0 * t) * 16000.0)
    }

    // Verify 0x800 special error value decodes to 0
    #expect(cdv_dv_audio_12to16(0x0800) == 0)

    let frame = makeSyntheticDVFrame(
        isPAL: false,
        is16x9: false,
        tc: (0, 12, 34, 29),
        recDate: (2024, 1, 5),
        recTime: (9, 8, 7),
        is12Bit32k: true,
        pcmStereo: expectedPCM
    )

    var info = cdv_dv_frame_info_t()
    let prc = frame.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, frame.count, &info)
    }
    #expect(prc == 0)
    #expect(info.standard == CDV_STD_NTSC)
    #expect(info.aspect == CDV_ASPECT_4_3)
    #expect(info.width == 720)
    #expect(info.height == 480)
    #expect(info.audio.valid)
    #expect(info.audio.sample_rate == 32000)
    #expect(info.audio.quantization_bits == 12)
    #expect(info.audio.samples_per_frame == 1067)

    var outPCM = [Int16](repeating: 0, count: samples * 2)
    var outCount: Int = 0
    let arc = frame.withUnsafeBytes { raw in
        outPCM.withUnsafeMutableBufferPointer { pcmPtr in
            cdv_dv_extract_audio(
                raw.bindMemory(to: UInt8.self).baseAddress,
                frame.count,
                &info,
                pcmPtr.baseAddress,
                samples,
                &outCount
            )
        }
    }
    #expect(arc == 0)
    #expect(outCount == samples)

    // 12-bit nonlinear companding max step is 64 at full scale
    for i in 0..<(samples * 2) {
        let diff = abs(Int(outPCM[i]) - Int(expectedPCM[i]))
        #expect(diff <= 64)
    }
}

@Test
func testType2OpenDMLMultiRIFF() throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-test-odml-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let aviURL = tmpDir.appendingPathComponent("multi.avi")
    let samples = 1920
    var pcm = [Int16](repeating: 0, count: samples * 2)
    for i in 0..<samples {
        pcm[i * 2 + 0] = Int16((i * 17) % 30000)
        pcm[i * 2 + 1] = Int16(-((i * 23) % 30000))
    }

    let frame = makeSyntheticDVFrame(
        isPAL: true,
        is16x9: true,
        tc: (0, 0, 1, 0),
        recDate: (2025, 8, 19),
        recTime: (12, 0, 0),
        pcmStereo: pcm
    )

    var info = cdv_dv_frame_info_t()
    _ = frame.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, frame.count, &info)
    }

    guard let writer = cdv_avi_open(aviURL.path, CDV_AVI_TYPE2, &info, 600 * 1024) else {
        Issue.record("cdv_avi_open returned nil")
        return
    }
    for _ in 0..<10 {
        let rc = frame.withUnsafeBytes { fraw in
            pcm.withUnsafeBufferPointer { praw in
                cdv_avi_write_frame(
                    writer,
                    fraw.bindMemory(to: UInt8.self).baseAddress,
                    frame.count,
                    praw.baseAddress,
                    samples
                )
            }
        }
        #expect(rc == 0)
    }
    #expect(cdv_avi_close(writer) == 0)

    let data = try Data(contentsOf: aviURL)
    #expect(readFourCC(data, 0) == "RIFF")
    #expect(readFourCC(data, 8) == "AVI ")

    var riffTypes: [String] = []
    var pos = 0
    var foundVprpAspect: UInt32 = 0
    var foundVprpBMHeight: UInt32 = 0
    var foundVprpBMWidth: UInt32 = 0
    var foundDmlhFrames: UInt32 = 0
    var foundIdx1 = false
    var vidSuperEntries: [(UInt64, UInt32, UInt32)] = []
    var audSuperEntries: [(UInt64, UInt32, UInt32)] = []

    while pos + 12 <= data.count {
        let fourcc = readFourCC(data, pos)
        let sz = Int(readLE32(data, pos + 4))
        let rtype = readFourCC(data, pos + 8)
        #expect(fourcc == "RIFF")
        riffTypes.append(rtype)

        if rtype == "AVI " {
            // Walk LIST hdrl
            var p = pos + 12
            let riffEnd = pos + 8 + sz
            while p + 8 <= riffEnd {
                let cid = readFourCC(data, p)
                let csz = Int(readLE32(data, p + 4))
                if cid == "LIST" {
                    let ltype = readFourCC(data, p + 8)
                    if ltype == "hdrl" {
                        var hp = p + 12
                        let hdrlEnd = p + 8 + csz
                        while hp + 8 <= hdrlEnd {
                            let hcid = readFourCC(data, hp)
                            let hcsz = Int(readLE32(data, hp + 4))
                            if hcid == "LIST" {
                                let lt = readFourCC(data, hp + 8)
                                if lt == "strl" {
                                    var sp = hp + 12
                                    let strlEnd = hp + 8 + hcsz
                                    var isVideo = false
                                    while sp + 8 <= strlEnd {
                                        let scid = readFourCC(data, sp)
                                        let scsz = Int(readLE32(data, sp + 4))
                                        if scid == "strh" {
                                            isVideo = (readFourCC(data, sp + 8) == "vids")
                                        } else if scid == "vprp" {
                                            foundVprpAspect = readLE32(data, sp + 8 + 20)
                                            foundVprpBMHeight = readLE32(data, sp + 8 + 36)
                                            foundVprpBMWidth = readLE32(data, sp + 8 + 40)
                                        } else if scid == "indx" {
                                            let nEntries = Int(readLE32(data, sp + 8 + 4))
                                            for ei in 0..<nEntries {
                                                let eOff = sp + 8 + 24 + ei * 16
                                                let entry = (
                                                    readLE64(data, eOff),
                                                    readLE32(data, eOff + 8),
                                                    readLE32(data, eOff + 12)
                                                )
                                                if isVideo {
                                                    vidSuperEntries.append(entry)
                                                } else {
                                                    audSuperEntries.append(entry)
                                                }
                                            }
                                        }
                                        sp += 8 + scsz + (scsz & 1)
                                    }
                                } else if lt == "odml" {
                                    if readFourCC(data, hp + 12) == "dmlh" {
                                        foundDmlhFrames = readLE32(data, hp + 20)
                                    }
                                }
                            }
                            hp += 8 + hcsz + (hcsz & 1)
                        }
                    }
                } else if cid == "idx1" {
                    foundIdx1 = true
                }
                p += 8 + csz + (csz & 1)
            }
        }

        pos += 8 + sz + (sz & 1)
    }

    #expect(riffTypes.count >= 3)
    #expect(riffTypes.first == "AVI ")
    #expect(riffTypes.filter { $0 == "AVIX" }.count >= 2)
    #expect(foundVprpAspect == ((16 << 16) | 9))
    #expect(foundVprpBMHeight == 576)
    #expect(foundVprpBMWidth == 720)
    #expect(foundDmlhFrames == 10)
    #expect(foundIdx1)
    #expect(vidSuperEntries.count == riffTypes.count)
    #expect(audSuperEntries.count == riffTypes.count)

    // Follow every super-index -> ix00/ix01 -> 00dc/01wb and verify payload integrity
    var totalVidFramesChecked = 0
    for (qwOff, dwSz, _) in vidSuperEntries {
        let off = Int(qwOff)
        #expect(readFourCC(data, off) == "ix00")
        #expect(Int(readLE32(data, off + 4)) + 8 == Int(dwSz))
        let n = Int(readLE32(data, off + 8 + 4))
        let base = Int(readLE64(data, off + 8 + 12))
        for i in 0..<n {
            let eOff = off + 8 + 24 + i * 8
            let relOff = Int(readLE32(data, eOff))
            let ckSize = Int(readLE32(data, eOff + 4))
            #expect(ckSize == frame.count)
            let payloadStart = base + relOff
            #expect(readFourCC(data, payloadStart - 8) == "00dc")
            #expect(Array(data[payloadStart..<(payloadStart + ckSize)]) == frame)
            totalVidFramesChecked += 1
        }
    }
    #expect(totalVidFramesChecked == 10)

    let expectedPCMData = pcm.withUnsafeBytes { Data($0) }
    var totalAudChunksChecked = 0
    for (qwOff, dwSz, _) in audSuperEntries {
        let off = Int(qwOff)
        #expect(readFourCC(data, off) == "ix01")
        #expect(Int(readLE32(data, off + 4)) + 8 == Int(dwSz))
        let n = Int(readLE32(data, off + 8 + 4))
        let base = Int(readLE64(data, off + 8 + 12))
        for i in 0..<n {
            let eOff = off + 8 + 24 + i * 8
            let relOff = Int(readLE32(data, eOff))
            let ckSize = Int(readLE32(data, eOff + 4))
            #expect(ckSize == expectedPCMData.count)
            let payloadStart = base + relOff
            #expect(readFourCC(data, payloadStart - 8) == "01wb")
            #expect(data[payloadStart..<(payloadStart + ckSize)] == expectedPCMData)
            totalAudChunksChecked += 1
        }
    }
    #expect(totalAudChunksChecked == 10)
}

@Test
func testType1AVI() throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-test-t1-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let aviURL = tmpDir.appendingPathComponent("type1.avi")
    let frame = makeSyntheticDVFrame(
        isPAL: true,
        is16x9: false,
        tc: (0, 0, 2, 0),
        recDate: (2025, 8, 19),
        recTime: (12, 1, 0)
    )
    var info = cdv_dv_frame_info_t()
    _ = frame.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, frame.count, &info)
    }

    guard let writer = cdv_avi_open(aviURL.path, CDV_AVI_TYPE1, &info, 0) else {
        Issue.record("cdv_avi_open Type-1 returned nil")
        return
    }
    for _ in 0..<3 {
        let rc = frame.withUnsafeBytes { fraw in
            cdv_avi_write_frame(
                writer,
                fraw.bindMemory(to: UInt8.self).baseAddress,
                frame.count,
                nil,
                0
            )
        }
        #expect(rc == 0)
    }
    #expect(cdv_avi_close(writer) == 0)

    let data = try Data(contentsOf: aviURL)
    #expect(readFourCC(data, 0) == "RIFF")
    #expect(readFourCC(data, 8) == "AVI ")
    // Verify avih dwStreams == 1 and strh fccType == "ivas"
    let avihOff = 12 + 12 + 8 // after LIST hdrl + avih header
    #expect(readLE32(data, avihOff + 24) == 1)
    let strhTypeOff = avihOff + 56 + 12 + 8 // LIST strl + strh header
    #expect(readFourCC(data, strhTypeOff) == "ivas")
    #expect(readFourCC(data, strhTypeOff + 4) == "dvsd")
    // strf DVINFO (32 bytes)
    let strfOff = strhTypeOff + 56
    #expect(readFourCC(data, strfOff) == "strf")
    #expect(readLE32(data, strfOff + 4) == 32)
}

@Test
func testWinDVSceneSplitting() throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-test-split-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let timestamps: [(Int, Int, Int)] = [
        (10, 0, 0),
        (10, 0, 1), // diff 1s <= 1s -> same file
        (10, 0, 5), // diff 4s > 1s -> split
        (10, 0, 6), // diff 1s <= 1s -> same file
        (10, 1, 0), // diff 54s > 1s -> split
        (10, 1, 0), // diff 0s -> same file
    ]

    let rc1: Int32 = tmpDir.path.withCString { dirPtr in
        "tape".withCString { pfxPtr in
            var opts = cdv_avi_session_opts_t()
            opts.output_dir = dirPtr
            opts.prefix = pfxPtr
            opts.avi_type = CDV_AVI_TYPE2
            opts.discontinuity_sec = 1
            opts.max_frames = 0
            guard let sess = cdv_avi_session_create(&opts) else { return -1 }

            for (idx, rt) in timestamps.enumerated() {
                let f = makeSyntheticDVFrame(
                    isPAL: true,
                    is16x9: true,
                    tc: (0, 0, idx, 0),
                    recDate: (2025, 8, 19),
                    recTime: rt
                )
                let prc = f.withUnsafeBytes { raw in
                    cdv_avi_session_push_frame(
                        sess,
                        raw.bindMemory(to: UInt8.self).baseAddress,
                        f.count,
                        nil
                    )
                }
                if prc != 0 {
                    _ = cdv_avi_session_close(sess)
                    return -1
                }
            }
            #expect(cdv_avi_session_files_created(sess) == 3)
            return cdv_avi_session_close(sess)
        }
    }
    #expect(rc1 == 0)

    let files = try FileManager.default.contentsOfDirectory(atPath: tmpDir.path).sorted()
    #expect(files == [
        "tape.25-08-19_10-00.00.avi",
        "tape.25-08-19_10-00.05.avi",
        "tape.25-08-19_10-01.00.avi",
    ])

    // Test max_frames = 1 splitting
    let tmpDir2 = tmpDir.appendingPathComponent("maxframes")
    try FileManager.default.createDirectory(at: tmpDir2, withIntermediateDirectories: true)
    let rc2: Int32 = tmpDir2.path.withCString { dirPtr in
        "clip".withCString { pfxPtr in
            var opts = cdv_avi_session_opts_t()
            opts.output_dir = dirPtr
            opts.prefix = pfxPtr
            opts.avi_type = CDV_AVI_TYPE2
            opts.discontinuity_sec = 0
            opts.max_frames = 1
            guard let sess = cdv_avi_session_create(&opts) else { return -1 }

            for i in 0..<3 {
                let f = makeSyntheticDVFrame(
                    isPAL: true,
                    is16x9: false,
                    tc: (0, 0, i, 0),
                    recDate: (2025, 8, 19),
                    recTime: (11, 0, i)
                )
                let prc = f.withUnsafeBytes { raw in
                    cdv_avi_session_push_frame(
                        sess,
                        raw.bindMemory(to: UInt8.self).baseAddress,
                        f.count,
                        nil
                    )
                }
                if prc != 0 {
                    _ = cdv_avi_session_close(sess)
                    return -1
                }
            }
            #expect(cdv_avi_session_files_created(sess) == 3)
            return cdv_avi_session_close(sess)
        }
    }
    #expect(rc2 == 0)
    let files2 = try FileManager.default.contentsOfDirectory(atPath: tmpDir2.path).sorted()
    #expect(files2.count == 3)
}

@Test
func testQuickTimeCompatFourCC() async throws {
    let tmpDir = FileManager.default.temporaryDirectory
        .appendingPathComponent("macdv-test-qt-\(UUID().uuidString)")
    try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: tmpDir) }

    let aviURL = tmpDir.appendingPathComponent("qt.avi")
    let samples = 1920
    let pcm = [Int16](repeating: 0, count: samples * 2)
    let frame = makeSyntheticDVFrame(
        isPAL: true,
        is16x9: true,
        tc: (0, 0, 1, 0),
        recDate: (2025, 8, 19),
        recTime: (12, 0, 0),
        pcmStereo: pcm
    )

    var info = cdv_dv_frame_info_t()
    _ = frame.withUnsafeBytes { raw in
        cdv_dv_parse_frame(raw.bindMemory(to: UInt8.self).baseAddress, frame.count, &info)
    }

    guard let writer = cdv_avi_open_ex(aviURL.path, CDV_AVI_TYPE2, &info, 0, true) else {
        Issue.record("cdv_avi_open_ex returned nil")
        return
    }
    for _ in 0..<5 {
        let rc = frame.withUnsafeBytes { fraw in
            pcm.withUnsafeBufferPointer { praw in
                cdv_avi_write_frame(
                    writer,
                    fraw.bindMemory(to: UInt8.self).baseAddress,
                    frame.count,
                    praw.baseAddress,
                    samples
                )
            }
        }
        #expect(rc == 0)
    }
    #expect(cdv_avi_close(writer) == 0)

    let data = try Data(contentsOf: aviURL)
    let strhHandlerOff = 12 + 12 + 8 + 56 + 12 + 8 + 4
    #expect(readFourCC(data, strhHandlerOff) == "dvcp")

    let asset = AVURLAsset(url: aviURL)
    let playable = try await asset.load(.isPlayable)
    #expect(playable == true)
}
