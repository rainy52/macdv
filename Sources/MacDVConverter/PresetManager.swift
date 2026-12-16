import Foundation

public enum PresetError: LocalizedError {
    case invalidName
    case builtInImmutable(String)
    case notFound(String)

    public var errorDescription: String? {
        switch self {
        case .invalidName:
            return "Preset name cannot be empty."
        case .builtInImmutable(let name):
            return "Built-in preset '\(name)' cannot be modified or deleted."
        case .notFound(let name):
            return "Preset '\(name)' not found."
        }
    }
}

public final class PresetManager {
    public static let builtInPresets: [ConversionPreset] = [
        ConversionPreset(
            name: "Auto (Smart Recommended)",
            isBuiltIn: true,
            settings: ConversionSettings(
                deinterlace: .auto,
                codec: .auto,
                aspect: .auto,
                videoBitrateMbps: nil,
                audioBitrateKbps: 192
            )
        ),
        ConversionPreset(
            name: "Apple Ecosystem (HEVC 50p/60p)",
            isBuiltIn: true,
            settings: ConversionSettings(
                deinterlace: .bob,
                codec: .hevc,
                aspect: .auto,
                videoBitrateMbps: nil,
                audioBitrateKbps: 256
            )
        ),
        ConversionPreset(
            name: "Universal Compatibility (H.264)",
            isBuiltIn: true,
            settings: ConversionSettings(
                deinterlace: .bob,
                codec: .h264,
                aspect: .auto,
                videoBitrateMbps: nil,
                audioBitrateKbps: 192
            )
        ),
        ConversionPreset(
            name: "High Bitrate Master",
            isBuiltIn: true,
            settings: ConversionSettings(
                deinterlace: .bob,
                codec: .hevc,
                aspect: .auto,
                videoBitrateMbps: 18.0,
                audioBitrateKbps: 320
            )
        ),
    ]

    public let storageURL: URL
    private var userPresets: [ConversionPreset] = []

    public static var defaultStorageURL: URL {
        let appSupport = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSHomeDirectory()).appendingPathComponent("Library/Application Support")
        return appSupport.appendingPathComponent("MacDV/presets.json")
    }

    public init(storageURL: URL? = nil) {
        self.storageURL = storageURL ?? PresetManager.defaultStorageURL
        load()
    }

    public var allPresets: [ConversionPreset] {
        Self.builtInPresets + userPresets
    }

    public func preset(named name: String) -> ConversionPreset? {
        allPresets.first { $0.name.caseInsensitiveCompare(name) == .orderedSame }
    }

    public func saveUserPreset(name: String, settings: ConversionSettings) throws {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            throw PresetError.invalidName
        }
        if Self.builtInPresets.contains(where: { $0.name.caseInsensitiveCompare(trimmed) == .orderedSame }) {
            throw PresetError.builtInImmutable(trimmed)
        }

        let newPreset = ConversionPreset(name: trimmed, isBuiltIn: false, settings: settings)
        if let idx = userPresets.firstIndex(where: { $0.name.caseInsensitiveCompare(trimmed) == .orderedSame }) {
            userPresets[idx] = newPreset
        } else {
            userPresets.append(newPreset)
        }
        try persist()
    }

    public func renameUserPreset(from oldName: String, to newName: String) throws {
        let trimmedNew = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedNew.isEmpty else {
            throw PresetError.invalidName
        }
        if Self.builtInPresets.contains(where: { $0.name.caseInsensitiveCompare(oldName) == .orderedSame }) {
            throw PresetError.builtInImmutable(oldName)
        }
        if Self.builtInPresets.contains(where: { $0.name.caseInsensitiveCompare(trimmedNew) == .orderedSame }) {
            throw PresetError.builtInImmutable(trimmedNew)
        }
        guard let idx = userPresets.firstIndex(where: { $0.name == oldName }) else {
            throw PresetError.notFound(oldName)
        }
        userPresets[idx].name = trimmedNew
        try persist()
    }

    public func deleteUserPreset(named name: String) throws {
        if Self.builtInPresets.contains(where: { $0.name.caseInsensitiveCompare(name) == .orderedSame }) {
            throw PresetError.builtInImmutable(name)
        }
        guard let idx = userPresets.firstIndex(where: { $0.name == name }) else {
            throw PresetError.notFound(name)
        }
        userPresets.remove(at: idx)
        try persist()
    }

    public func load() {
        guard FileManager.default.fileExists(atPath: storageURL.path) else {
            userPresets = []
            return
        }
        do {
            let data = try Data(contentsOf: storageURL)
            let decoded = try JSONDecoder().decode([ConversionPreset].self, from: data)
            userPresets = decoded.map {
                ConversionPreset(name: $0.name, isBuiltIn: false, settings: $0.settings)
            }
        } catch {
            userPresets = []
        }
    }

    private func persist() throws {
        let dir = storageURL.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try enc.encode(userPresets)
        try data.write(to: storageURL, options: .atomic)
    }
}
