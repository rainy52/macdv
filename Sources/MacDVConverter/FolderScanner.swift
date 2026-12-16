import Foundation

public struct ScannedMediaFile: Equatable, Sendable {
    public let inputURL: URL
    public let relativeSubpath: String
    public let outputURL: URL
    public let shouldSkip: Bool
}

public enum FolderScanner {
    public static let supportedExtensions: Set<String> = ["avi", "dv"]

    public static func scan(
        inputs: [URL],
        recursive: Bool,
        destination: OutputDestination,
        conflictPolicy: ConflictPolicy
    ) -> [ScannedMediaFile] {
        let fm = FileManager.default
        var collected: [(input: URL, relPath: String)] = []
        var seenInputs = Set<String>()

        for rawURL in inputs {
            let url = rawURL.standardizedFileURL
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: url.path, isDirectory: &isDir) else {
                continue
            }

            if !isDir.boolValue {
                guard isSupportedMediaFile(url) else { continue }
                if seenInputs.insert(url.path).inserted {
                    collected.append((url, url.lastPathComponent))
                }
                continue
            }

            if recursive {
                let rootPath = url.path.hasSuffix("/") ? url.path : (url.path + "/")
                guard let enumerator = fm.enumerator(
                    at: url,
                    includingPropertiesForKeys: [.isRegularFileKey, .isDirectoryKey],
                    options: [.skipsHiddenFiles, .skipsPackageDescendants]
                ) else {
                    continue
                }
                for case let itemURL as URL in enumerator {
                    let std = itemURL.standardizedFileURL
                    let vals = try? std.resourceValues(forKeys: [.isRegularFileKey])
                    guard vals?.isRegularFile == true, isSupportedMediaFile(std) else { continue }
                    let rel = std.path.hasPrefix(rootPath)
                        ? String(std.path.dropFirst(rootPath.count))
                        : std.lastPathComponent
                    if seenInputs.insert(std.path).inserted {
                        collected.append((std, rel))
                    }
                }
            } else {
                let items = (try? fm.contentsOfDirectory(
                    at: url,
                    includingPropertiesForKeys: [.isRegularFileKey],
                    options: [.skipsHiddenFiles]
                )) ?? []
                for itemURL in items {
                    let std = itemURL.standardizedFileURL
                    let vals = try? std.resourceValues(forKeys: [.isRegularFileKey])
                    guard vals?.isRegularFile == true, isSupportedMediaFile(std) else { continue }
                    if seenInputs.insert(std.path).inserted {
                        collected.append((std, std.lastPathComponent))
                    }
                }
            }
        }

        collected.sort { $0.input.path < $1.input.path }

        var claimedOutputs = Set<String>()
        var results: [ScannedMediaFile] = []

        for (inputURL, relPath) in collected {
            let baseOutput: URL = {
                switch destination {
                case .nextToOriginals:
                    return inputURL.deletingPathExtension().appendingPathExtension("mp4")
                case .mirrorTree(let outRoot):
                    let relNoExt = (relPath as NSString).deletingPathExtension
                    return outRoot
                        .standardizedFileURL
                        .appendingPathComponent(relNoExt)
                        .appendingPathExtension("mp4")
                case .singleFile(let fileURL):
                    if collected.count == 1 {
                        return fileURL.standardizedFileURL
                    }
                    let relNoExt = (relPath as NSString).deletingPathExtension
                    return fileURL.deletingLastPathComponent()
                        .appendingPathComponent(relNoExt)
                        .appendingPathExtension("mp4")
                }
            }()

            let (finalOutput, shouldSkip) = resolveConflict(
                desired: baseOutput,
                policy: conflictPolicy,
                claimed: &claimedOutputs
            )
            results.append(
                ScannedMediaFile(
                    inputURL: inputURL,
                    relativeSubpath: relPath,
                    outputURL: finalOutput,
                    shouldSkip: shouldSkip
                )
            )
        }

        return results
    }

    private static func isSupportedMediaFile(_ url: URL) -> Bool {
        let name = url.lastPathComponent
        if name.hasPrefix(".") {
            return false
        }
        return supportedExtensions.contains(url.pathExtension.lowercased())
    }

    private static func resolveConflict(
        desired: URL,
        policy: ConflictPolicy,
        claimed: inout Set<String>
    ) -> (URL, Bool) {
        let fm = FileManager.default
        let existsOnDisk = fm.fileExists(atPath: desired.path)
        let alreadyClaimed = claimed.contains(desired.path)

        switch policy {
        case .skip:
            if existsOnDisk || alreadyClaimed {
                return (desired, true)
            }
            claimed.insert(desired.path)
            return (desired, false)

        case .overwrite:
            claimed.insert(desired.path)
            return (desired, false)

        case .rename:
            if !existsOnDisk && !alreadyClaimed {
                claimed.insert(desired.path)
                return (desired, false)
            }
            let dir = desired.deletingLastPathComponent()
            let stem = desired.deletingPathExtension().lastPathComponent
            let ext = desired.pathExtension.isEmpty ? "mp4" : desired.pathExtension
            var idx = 1
            while true {
                let candidate = dir.appendingPathComponent("\(stem)_\(idx).\(ext)")
                if !fm.fileExists(atPath: candidate.path) && !claimed.contains(candidate.path) {
                    claimed.insert(candidate.path)
                    return (candidate, false)
                }
                idx += 1
            }
        }
    }
}
