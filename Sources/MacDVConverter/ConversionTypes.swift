import Foundation

public enum DeinterlaceMode: String, Codable, CaseIterable, Sendable {
    case auto
    case bob
    case standard
    case off

    public var displayName: String {
        switch self {
        case .auto: return "Auto"
        case .bob: return "Bob (50p / 59.94p)"
        case .standard: return "Standard (25p / 29.97p)"
        case .off: return "Off (Keep Interlaced)"
        }
    }

    public static func parseCLI(_ raw: String) -> DeinterlaceMode? {
        switch raw.lowercased() {
        case "auto": return .auto
        case "bob": return .bob
        case "standard", "std": return .standard
        case "off", "none": return .off
        default: return nil
        }
    }
}

public enum VideoCodecOption: String, Codable, CaseIterable, Sendable {
    case auto
    case hevc
    case h264

    public var displayName: String {
        switch self {
        case .auto: return "Auto"
        case .hevc: return "HEVC (H.265)"
        case .h264: return "H.264 (High Profile)"
        }
    }

    public static func parseCLI(_ raw: String) -> VideoCodecOption? {
        switch raw.lowercased() {
        case "auto": return .auto
        case "hevc", "h265", "h.265": return .hevc
        case "h264", "h.264", "avc": return .h264
        default: return nil
        }
    }
}

public enum AspectRatioOption: String, Codable, CaseIterable, Sendable {
    case auto
    case force4x3
    case force16x9
    case original

    public var displayName: String {
        switch self {
        case .auto: return "Auto"
        case .force4x3: return "Force 4:3"
        case .force16x9: return "Force 16:9"
        case .original: return "Original Pixels (720×576 / 720×480)"
        }
    }

    public static func parseCLI(_ raw: String) -> AspectRatioOption? {
        switch raw.lowercased() {
        case "auto": return .auto
        case "4:3", "4x3": return .force4x3
        case "16:9", "16x9": return .force16x9
        case "original", "orig": return .original
        default: return nil
        }
    }
}

public enum ConflictPolicy: String, Codable, CaseIterable, Sendable {
    case skip
    case overwrite
    case rename

    public var displayName: String {
        switch self {
        case .skip: return "Skip existing"
        case .overwrite: return "Overwrite"
        case .rename: return "Auto-rename (clip_1.mp4)"
        }
    }

    public static func parseCLI(_ raw: String) -> ConflictPolicy? {
        switch raw.lowercased() {
        case "skip": return .skip
        case "overwrite": return .overwrite
        case "rename", "auto-rename": return .rename
        default: return nil
        }
    }
}

public enum OutputDestination: Equatable, Sendable {
    case nextToOriginals
    case mirrorTree(URL)
    case singleFile(URL)
}

public struct ConversionSettings: Codable, Equatable, Sendable {
    public var deinterlace: DeinterlaceMode
    public var codec: VideoCodecOption
    public var aspect: AspectRatioOption
    public var videoBitrateMbps: Double? // nil = Auto
    public var audioBitrateKbps: Int

    public init(
        deinterlace: DeinterlaceMode = .auto,
        codec: VideoCodecOption = .auto,
        aspect: AspectRatioOption = .auto,
        videoBitrateMbps: Double? = nil,
        audioBitrateKbps: Int = 192
    ) {
        self.deinterlace = deinterlace
        self.codec = codec
        self.aspect = aspect
        self.videoBitrateMbps = videoBitrateMbps
        self.audioBitrateKbps = audioBitrateKbps
    }
}

public struct ConversionPreset: Codable, Equatable, Identifiable, Sendable {
    public var id: String { name }
    public var name: String
    public var isBuiltIn: Bool
    public var settings: ConversionSettings

    public init(name: String, isBuiltIn: Bool, settings: ConversionSettings) {
        self.name = name
        self.isBuiltIn = isBuiltIn
        self.settings = settings
    }
}
