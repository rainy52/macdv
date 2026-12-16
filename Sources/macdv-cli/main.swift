import CDVCore
import Foundation
import MacDVConverter

private func printPresets() {
    let pm = PresetManager()
    print("=== MacDV Presets (\(pm.storageURL.path)) ===")
    for p in pm.allPresets {
        let tag = p.isBuiltIn ? "[built-in]" : "[user]"
        let br = p.settings.videoBitrateMbps.map { String(format: "%.1f Mbps", $0) } ?? "Auto"
        print("  - \(p.name) \(tag)")
        print("      deinterlace=\(p.settings.deinterlace.rawValue), codec=\(p.settings.codec.rawValue), aspect=\(p.settings.aspect.rawValue), bitrate=\(br), audio=\(p.settings.audioBitrateKbps)k")
    }
}

private func runConvertCLI(_ args: [String]) -> Int32 {
    var inputPath: String?
    var outPath: String?
    var recursive = false
    var presetName: String?
    var deintOverride: DeinterlaceMode?
    var codecOverride: VideoCodecOption?
    var aspectOverride: AspectRatioOption?
    var bitrateOverride: Double?
    var audioBitrateOverride: Int?
    var conflictPolicy: ConflictPolicy = .rename

    var i = 1
    while i < args.count {
        let a = args[i]
        switch a {
        case "--convert":
            guard i + 1 < args.count else {
                fputs("Error: --convert requires a file or folder path\n", stderr)
                return 2
            }
            inputPath = args[i + 1]
            i += 2
        case "-r", "--recursive":
            recursive = true
            i += 1
        case "--out", "-o":
            guard i + 1 < args.count else {
                fputs("Error: --out requires a path\n", stderr)
                return 2
            }
            outPath = args[i + 1]
            i += 2
        case "--preset":
            guard i + 1 < args.count else {
                fputs("Error: --preset requires a preset name\n", stderr)
                return 2
            }
            presetName = args[i + 1]
            i += 2
        case "--deinterlace":
            guard i + 1 < args.count, let v = DeinterlaceMode.parseCLI(args[i + 1]) else {
                fputs("Error: --deinterlace must be auto|bob|standard|off\n", stderr)
                return 2
            }
            deintOverride = v
            i += 2
        case "--codec":
            guard i + 1 < args.count, let v = VideoCodecOption.parseCLI(args[i + 1]) else {
                fputs("Error: --codec must be auto|hevc|h264\n", stderr)
                return 2
            }
            codecOverride = v
            i += 2
        case "--aspect":
            guard i + 1 < args.count, let v = AspectRatioOption.parseCLI(args[i + 1]) else {
                fputs("Error: --aspect must be auto|4:3|16:9|original\n", stderr)
                return 2
            }
            aspectOverride = v
            i += 2
        case "--bitrate":
            guard i + 1 < args.count, let v = Double(args[i + 1]), v > 0 else {
                fputs("Error: --bitrate requires a positive number in Mbps\n", stderr)
                return 2
            }
            bitrateOverride = v
            i += 2
        case "--audio-bitrate":
            guard i + 1 < args.count, let v = Int(args[i + 1]), [128, 192, 256, 320].contains(v) else {
                fputs("Error: --audio-bitrate must be 128, 192, 256, or 320\n", stderr)
                return 2
            }
            audioBitrateOverride = v
            i += 2
        case "--on-exists":
            guard i + 1 < args.count, let v = ConflictPolicy.parseCLI(args[i + 1]) else {
                fputs("Error: --on-exists must be skip|overwrite|rename\n", stderr)
                return 2
            }
            conflictPolicy = v
            i += 2
        default:
            fputs("Error: unknown option '\(a)' for --convert\n", stderr)
            return 2
        }
    }

    guard let rawIn = inputPath else {
        fputs("Error: missing input path\n", stderr)
        return 2
    }

    let inURL = URL(fileURLWithPath: (rawIn as NSString).expandingTildeInPath).standardizedFileURL
    var inIsDir: ObjCBool = false
    guard FileManager.default.fileExists(atPath: inURL.path, isDirectory: &inIsDir) else {
        fputs("Error: input path does not exist: \(inURL.path)\n", stderr)
        return 1
    }

    let pm = PresetManager()
    var settings = ConversionSettings()
    var activePresetLabel = "Auto (Smart Recommended)"
    if let pName = presetName {
        guard let found = pm.preset(named: pName) else {
            fputs("Error: preset '\(pName)' not found. Run --list-presets.\n", stderr)
            return 1
        }
        settings = found.settings
        activePresetLabel = found.name
    }

    if let d = deintOverride { settings.deinterlace = d }
    if let c = codecOverride { settings.codec = c }
    if let a = aspectOverride { settings.aspect = a }
    if let b = bitrateOverride { settings.videoBitrateMbps = b }
    if let ab = audioBitrateOverride { settings.audioBitrateKbps = ab }

    let destination: OutputDestination = {
        guard let rawOut = outPath else {
            return .nextToOriginals
        }
        let outURL = URL(fileURLWithPath: (rawOut as NSString).expandingTildeInPath).standardizedFileURL
        var outIsDir: ObjCBool = false
        let exists = FileManager.default.fileExists(atPath: outURL.path, isDirectory: &outIsDir)
        if !inIsDir.boolValue && ((!exists && outURL.pathExtension.lowercased() == "mp4") || (exists && !outIsDir.boolValue)) {
            return .singleFile(outURL)
        }
        return .mirrorTree(outURL)
    }()

    let scanned = FolderScanner.scan(
        inputs: [inURL],
        recursive: recursive,
        destination: destination,
        conflictPolicy: conflictPolicy
    )

    if scanned.isEmpty {
        print("No supported .avi or .dv files found at: \(inURL.path)")
        return 1
    }

    let queue = BatchConversionQueue()
    let added = queue.addScannedFiles(scanned)
    let jobs = queue.currentJobs()

    if jobs.isEmpty {
        print("Found \(scanned.count) file(s), but none contained valid DV streams.")
        return 1
    }

    print("=== MacDV MP4 Converter ===")
    print("  Input            : \(inURL.path) (\(recursive ? "recursive" : "top-level"))")
    print("  Files queued     : \(added) (scanned \(scanned.count))")
    print("  Preset           : \(activePresetLabel)")
    print("  Settings         : deinterlace=\(settings.deinterlace.rawValue)\(deintOverride != nil ? " [user]" : " [preset/auto]"), "
        + "codec=\(settings.codec.rawValue)\(codecOverride != nil ? " [user]" : " [preset/auto]"), "
        + "aspect=\(settings.aspect.rawValue)\(aspectOverride != nil ? " [user]" : " [preset/auto]"), "
        + "bitrate=\(settings.videoBitrateMbps.map { String(format: "%.1fM", $0) } ?? "auto")\(bitrateOverride != nil ? " [user]" : ""), "
        + "audio=\(settings.audioBitrateKbps)k")
    print("  Conflict policy  : \(conflictPolicy.rawValue)")
    print("")
    for (idx, j) in jobs.enumerated() {
        let res = MediaAnalyzer.resolve(settings: settings, for: j.mediaInfo)
        let statusTag = (j.status == .skipped) ? " [SKIP]" : ""
        print("  [\(idx + 1)/\(jobs.count)] \(j.relativeSubpath)\(statusTag)")
        print("      Source : \(j.mediaInfo.shortSummary)")
        print("      Target : \(res.summaryLine) -> \(j.outputURL.path)")
    }
    print("")

    let sem = DispatchSemaphore(value: 0)
    var lastPrintedPct = -1
    var finalJobs: [ConversionJob] = []

    queue.start(
        settings: settings,
        onUpdate: { prog in
            let pct = Int((prog.overallFraction * 100.0).rounded())
            if pct != lastPrintedPct && (pct % 10 == 0 || pct == 100) {
                lastPrintedPct = pct
                let cur = prog.jobs[prog.currentIndex]
                print("[convert] Overall \(pct)% | \(cur.inputURL.lastPathComponent): \(cur.status.displayText)")
                fflush(stdout)
            }
        },
        onFinished: { prog in
            finalJobs = prog.jobs
            sem.signal()
        }
    )

    sem.wait()

    let doneCount = finalJobs.filter { $0.status == .completed }.count
    let skipCount = finalJobs.filter { $0.status == .skipped }.count
    let failCount = finalJobs.filter {
        if case .failed = $0.status { return true }
        return false
    }.count

    print("\n=== Conversion Summary ===")
    print("  Completed : \(doneCount)")
    print("  Skipped   : \(skipCount)")
    print("  Failed    : \(failCount)")
    for j in finalJobs {
        if case .failed(let msg) = j.status {
            fputs("  FAIL \(j.inputURL.lastPathComponent): \(msg)\n", stderr)
        }
    }

    return failCount == 0 ? 0 : 1
}

let args = CommandLine.arguments
if args.contains("--list-presets") {
    printPresets()
    exit(0)
}
if args.contains("--convert") {
    exit(runConvertCLI(args))
}
exit(cdv_cli_legacy_main(CommandLine.argc, CommandLine.unsafeArgv))
