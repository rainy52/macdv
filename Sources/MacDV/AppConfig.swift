import Foundation

struct AppConfig: Equatable {
    var outputDir: String
    var prefix: String
    var discontinuitySec: Int
    var maxFrames: UInt64
    var aviType: Int      // 2 = Type-2 (vids+auds), 1 = Type-1 (ivas)
    var qtCompat: Bool    // false = dvsd, true = dvcp/dvc
    var previewEnabled: Bool
    var autoQueueMP4: Bool

    private enum Keys {
        static let outputDir = "MacDV.outputDir"
        static let prefix = "MacDV.prefix"
        static let discontinuitySec = "MacDV.discontinuitySec"
        static let maxFrames = "MacDV.maxFrames"
        static let aviType = "MacDV.aviType"
        static let qtCompat = "MacDV.qtCompat"
        static let previewEnabled = "MacDV.previewEnabled"
        static let autoQueueMP4 = "MacDV.autoQueueMP4"
    }

    static var defaultOutputDir: String {
        let movies = FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask).first
        let base = movies?.appendingPathComponent("MacDV").path
            ?? (NSHomeDirectory() + "/Movies/MacDV")
        return base
    }

    static func load() -> AppConfig {
        let ud = UserDefaults.standard
        let dir = ud.string(forKey: Keys.outputDir) ?? defaultOutputDir
        let pfx = ud.string(forKey: Keys.prefix) ?? "tape"
        let disc = ud.object(forKey: Keys.discontinuitySec) != nil
            ? ud.integer(forKey: Keys.discontinuitySec)
            : 1
        let maxF = ud.object(forKey: Keys.maxFrames) != nil
            ? UInt64(max(0, ud.integer(forKey: Keys.maxFrames)))
            : 0
        let typeVal = ud.object(forKey: Keys.aviType) != nil
            ? ud.integer(forKey: Keys.aviType)
            : 2
        let qt = ud.bool(forKey: Keys.qtCompat)
        let prev = ud.object(forKey: Keys.previewEnabled) != nil
            ? ud.bool(forKey: Keys.previewEnabled)
            : true
        let autoQ = ud.bool(forKey: Keys.autoQueueMP4)

        return AppConfig(
            outputDir: dir,
            prefix: pfx.isEmpty ? "tape" : pfx,
            discontinuitySec: max(0, disc),
            maxFrames: maxF,
            aviType: (typeVal == 1) ? 1 : 2,
            qtCompat: qt,
            previewEnabled: prev,
            autoQueueMP4: autoQ
        )
    }

    func save() {
        let ud = UserDefaults.standard
        ud.set(outputDir, forKey: Keys.outputDir)
        ud.set(prefix, forKey: Keys.prefix)
        ud.set(discontinuitySec, forKey: Keys.discontinuitySec)
        ud.set(Int(min(maxFrames, UInt64(Int.max))), forKey: Keys.maxFrames)
        ud.set(aviType, forKey: Keys.aviType)
        ud.set(qtCompat, forKey: Keys.qtCompat)
        ud.set(previewEnabled, forKey: Keys.previewEnabled)
        ud.set(autoQueueMP4, forKey: Keys.autoQueueMP4)
    }
}
