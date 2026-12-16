import CDVCore
import CoreMedia
import Foundation
import VideoToolbox

public struct MediaInfo: Equatable, Sendable {
    public let url: URL
    public let fileSizeBytes: UInt64
    public let isAVI: Bool
    public let aviType: Int
    public let isPAL: Bool
    public let width: Int
    public let height: Int
    public let is16x9: Bool
    public let isInterlaced: Bool
    public let baseFPS: Double
    public let totalFrames: UInt64
    public let durationSec: Double
    public let audioSampleRate: Int
    public let audioBits: Int
    public let audioChannels: Int

    public var standardLabel: String { isPAL ? "PAL" : "NTSC" }
    public var aspectLabel: String { is16x9 ? "16:9" : "4:3" }
    public var scanLabel: String {
        let fpsInt = isPAL ? 25 : 30
        return isInterlaced ? "\(fpsInt)i" : "\(fpsInt)p"
    }

    public var shortSummary: String {
        let mins = Int(durationSec) / 60
        let secs = Int(durationSec) % 60
        let mb = Double(fileSizeBytes) / (1024.0 * 1024.0)
        return String(format: "%@ %@ %@ • %d:%02d • %.1f MB",
                      standardLabel, aspectLabel, scanLabel, mins, secs, mb)
    }
}

public struct ResolvedSettings: Equatable, Sendable {
    public let deinterlace: DeinterlaceMode   // .bob, .standard, or .off
    public let deinterlaceIsAuto: Bool
    public let outputFPS: Double
    public let codec: VideoCodecOption          // .hevc or .h264
    public let codecIsAuto: Bool
    public let aspect: AspectRatioOption        // .force4x3, .force16x9, or .original
    public let aspectIsAuto: Bool
    public let outputWidth: Int
    public let outputHeight: Int
    public let videoBitrateMbps: Double
    public let bitrateIsAuto: Bool
    public let audioBitrateKbps: Int
    public let hardwareHEVCAvailable: Bool

    public var summaryLine: String {
        let dTag = deinterlaceIsAuto ? "Auto->\(deinterlace.rawValue)" : deinterlace.rawValue
        let cTag = codecIsAuto ? "Auto->\(codec.rawValue.uppercased())" : codec.rawValue.uppercased()
        let aTag = aspectIsAuto ? "Auto->\(outputWidth)x\(outputHeight)" : "\(outputWidth)x\(outputHeight)"
        let bTag = bitrateIsAuto
            ? String(format: "Auto->%.1fM", videoBitrateMbps)
            : String(format: "%.1fM", videoBitrateMbps)
        return "\(cTag), \(dTag) (\(String(format: "%.2f", outputFPS)) fps), \(aTag), \(bTag), AAC \(audioBitrateKbps)k"
    }
}

public enum MediaAnalyzerError: LocalizedError {
    case cannotOpen(String)
    case unsupportedFormat(String)

    public var errorDescription: String? {
        switch self {
        case .cannotOpen(let path):
            return "Cannot open or parse DV/AVI file: \(path)"
        case .unsupportedFormat(let path):
            return "File does not contain valid PAL/NTSC DV video: \(path)"
        }
    }
}

public enum MediaAnalyzer {
    public static func isHardwareHEVCEncoderAvailable() -> Bool {
        var listRef: CFArray?
        let status = VTCopyVideoEncoderList(nil, &listRef)
        if status == noErr, let arr = listRef as? [[String: Any]] {
            for item in arr {
                let codecType = item[kVTVideoEncoderList_CodecType as String] as? UInt32
                let isHW = (item[kVTVideoEncoderList_IsHardwareAccelerated as String] as? Bool) ?? false
                if codecType == kCMVideoCodecType_HEVC && isHW {
                    return true
                }
            }
            for item in arr {
                let codecType = item[kVTVideoEncoderList_CodecType as String] as? UInt32
                if codecType == kCMVideoCodecType_HEVC {
                    return true
                }
            }
        }
        return VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)
    }

    public static func analyze(url: URL) throws -> MediaInfo {
        var probe = cdv_media_probe_t()
        let rc = url.path.withCString { cpath in
            cdv_media_probe(cpath, &probe)
        }
        guard rc == 0 else {
            throw MediaAnalyzerError.cannotOpen(url.path)
        }

        let ff = probe.first_frame
        guard ff.standard == CDV_STD_PAL || ff.standard == CDV_STD_NTSC else {
            throw MediaAnalyzerError.unsupportedFormat(url.path)
        }

        let isPAL = (ff.standard == CDV_STD_PAL)
        let baseFPS = isPAL ? 25.0 : (30000.0 / 1001.0)
        let sampleRate: Int = {
            if probe.avi_audio_sample_rate > 0 { return Int(probe.avi_audio_sample_rate) }
            if ff.audio.sample_rate > 0 { return Int(ff.audio.sample_rate) }
            return 48000
        }()
        let audioBits: Int = {
            if probe.avi_audio_bits > 0 { return Int(probe.avi_audio_bits) }
            if ff.audio.quantization_bits > 0 { return Int(ff.audio.quantization_bits) }
            return 16
        }()
        let audioCh: Int = {
            if probe.avi_audio_channels > 0 { return Int(probe.avi_audio_channels) }
            return 2
        }()

        return MediaInfo(
            url: url,
            fileSizeBytes: probe.file_size_bytes,
            isAVI: probe.is_avi,
            aviType: Int(probe.avi_type.rawValue),
            isPAL: isPAL,
            width: Int(ff.width),
            height: Int(ff.height),
            is16x9: (ff.aspect == CDV_ASPECT_16_9),
            isInterlaced: ff.interlaced,
            baseFPS: baseFPS,
            totalFrames: probe.total_frames,
            durationSec: probe.duration_sec,
            audioSampleRate: sampleRate,
            audioBits: audioBits,
            audioChannels: audioCh
        )
    }

    public static func resolve(settings: ConversionSettings, for info: MediaInfo) -> ResolvedSettings {
        let hwHEVC = isHardwareHEVCEncoderAvailable()

        let deintIsAuto = (settings.deinterlace == .auto)
        let resolvedDeint: DeinterlaceMode = deintIsAuto
            ? (info.isInterlaced ? .bob : .off)
            : settings.deinterlace

        let outputFPS: Double = (resolvedDeint == .bob) ? (info.baseFPS * 2.0) : info.baseFPS

        let codecIsAuto = (settings.codec == .auto)
        let resolvedCodec: VideoCodecOption = codecIsAuto
            ? (hwHEVC ? .hevc : .h264)
            : settings.codec

        let aspectIsAuto = (settings.aspect == .auto)
        let resolvedAspect: AspectRatioOption = aspectIsAuto
            ? (info.is16x9 ? .force16x9 : .force4x3)
            : settings.aspect

        let (outW, outH): (Int, Int) = {
            switch resolvedAspect {
            case .original, .auto:
                return (info.width, info.height)
            case .force4x3:
                return info.isPAL ? (768, 576) : (640, 480)
            case .force16x9:
                return info.isPAL ? (1024, 576) : (854, 480)
            }
        }()

        let bitrateIsAuto = (settings.videoBitrateMbps == nil)
        let resolvedBitrate: Double = {
            if let manual = settings.videoBitrateMbps {
                return max(0.5, min(100.0, manual))
            }
            let is16x9 = (resolvedAspect == .force16x9)
            let base: Double
            if resolvedCodec == .hevc {
                base = is16x9 ? 10.0 : 8.5
            } else {
                base = is16x9 ? 14.0 : 12.0
            }
            if resolvedDeint == .bob {
                return base
            }
            let scaled = (base * 0.7 * 2.0).rounded() / 2.0
            return max(4.0, scaled)
        }()

        let allowedAudio = [128, 192, 256, 320]
        let audioKbps = allowedAudio.contains(settings.audioBitrateKbps) ? settings.audioBitrateKbps : 192

        return ResolvedSettings(
            deinterlace: resolvedDeint,
            deinterlaceIsAuto: deintIsAuto,
            outputFPS: outputFPS,
            codec: resolvedCodec,
            codecIsAuto: codecIsAuto,
            aspect: resolvedAspect,
            aspectIsAuto: aspectIsAuto,
            outputWidth: outW,
            outputHeight: outH,
            videoBitrateMbps: resolvedBitrate,
            bitrateIsAuto: bitrateIsAuto,
            audioBitrateKbps: audioKbps,
            hardwareHEVCAvailable: hwHEVC
        )
    }
}
