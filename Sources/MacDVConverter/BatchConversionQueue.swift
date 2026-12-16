import Foundation

public enum JobStatus: Equatable, Sendable {
    case pending
    case running(fraction: Double, speedX: Double, etaSec: Double)
    case completed
    case skipped
    case failed(String)
    case cancelled

    public var displayText: String {
        switch self {
        case .pending:
            return "Pending"
        case .running(let frac, let speedX, let etaSec):
            return String(format: "%.0f%% (%.1fx, ETA %ds)", frac * 100.0, speedX, max(0, Int(etaSec.rounded())))
        case .completed:
            return "Done"
        case .skipped:
            return "Skipped"
        case .failed(let msg):
            return "Failed: \(msg)"
        case .cancelled:
            return "Cancelled"
        }
    }
}

public struct ConversionJob: Identifiable, Sendable {
    public let id: UUID
    public let inputURL: URL
    public let relativeSubpath: String
    public let outputURL: URL
    public let mediaInfo: MediaInfo
    public var status: JobStatus

    public init(
        id: UUID = UUID(),
        inputURL: URL,
        relativeSubpath: String,
        outputURL: URL,
        mediaInfo: MediaInfo,
        status: JobStatus = .pending
    ) {
        self.id = id
        self.inputURL = inputURL
        self.relativeSubpath = relativeSubpath
        self.outputURL = outputURL
        self.mediaInfo = mediaInfo
        self.status = status
    }
}

public struct BatchProgress: Sendable {
    public let jobs: [ConversionJob]
    public let currentIndex: Int
    public let overallFraction: Double
    public let isRunning: Bool
    public let isPaused: Bool
}

public final class BatchConversionQueue {
    private let lock = NSLock()
    private var jobs: [ConversionJob] = []
    private var running = false
    private var currentControl: TranscodeControl?

    public init() {}

    public func currentJobs() -> [ConversionJob] {
        lock.lock()
        defer { lock.unlock() }
        return jobs
    }

    public var isRunning: Bool {
        lock.lock()
        defer { lock.unlock() }
        return running
    }

    public var isPaused: Bool {
        lock.lock()
        defer { lock.unlock() }
        return currentControl?.isPaused ?? false
    }

    public func addScannedFiles(_ scanned: [ScannedMediaFile]) -> Int {
        var added = 0
        for item in scanned {
            guard let info = try? MediaAnalyzer.analyze(url: item.inputURL) else {
                continue
            }
            lock.lock()
            let duplicate = jobs.contains { $0.inputURL.standardizedFileURL == item.inputURL.standardizedFileURL }
            if !duplicate {
                let st: JobStatus = item.shouldSkip ? .skipped : .pending
                jobs.append(
                    ConversionJob(
                        inputURL: item.inputURL,
                        relativeSubpath: item.relativeSubpath,
                        outputURL: item.outputURL,
                        mediaInfo: info,
                        status: st
                    )
                )
                added += 1
            }
            lock.unlock()
        }
        return added
    }

    public func replaceWithScannedFiles(_ scanned: [ScannedMediaFile]) -> Int {
        lock.lock()
        guard !running else {
            lock.unlock()
            return 0
        }
        jobs.removeAll()
        lock.unlock()
        return addScannedFiles(scanned)
    }

    public func removeJobs(at indices: IndexSet) {
        lock.lock()
        defer { lock.unlock() }
        guard !running else { return }
        for idx in indices.sorted(by: >) {
            if idx >= 0 && idx < jobs.count {
                jobs.remove(at: idx)
            }
        }
    }

    public func clear() {
        lock.lock()
        defer { lock.unlock() }
        guard !running else { return }
        jobs.removeAll()
    }

    public func recalculateOutputs(destination: OutputDestination, conflictPolicy: ConflictPolicy) {
        lock.lock()
        let snapshot = jobs
        lock.unlock()

        var updated: [ConversionJob] = []
        var claimed = Set<String>()
        let fm = FileManager.default

        for var job in snapshot {
            let baseOutput: URL = {
                switch destination {
                case .nextToOriginals:
                    return job.inputURL.deletingPathExtension().appendingPathExtension("mp4")
                case .mirrorTree(let outRoot):
                    let relNoExt = (job.relativeSubpath as NSString).deletingPathExtension
                    return outRoot.standardizedFileURL
                        .appendingPathComponent(relNoExt)
                        .appendingPathExtension("mp4")
                case .singleFile(let fileURL):
                    if snapshot.count == 1 {
                        return fileURL.standardizedFileURL
                    }
                    let relNoExt = (job.relativeSubpath as NSString).deletingPathExtension
                    return fileURL.deletingLastPathComponent()
                        .appendingPathComponent(relNoExt)
                        .appendingPathExtension("mp4")
                }
            }()

            var finalOut = baseOutput
            var shouldSkip = false

            let exists = fm.fileExists(atPath: baseOutput.path) || claimed.contains(baseOutput.path)
            switch conflictPolicy {
            case .skip:
                if exists {
                    shouldSkip = true
                } else {
                    claimed.insert(baseOutput.path)
                }
            case .overwrite:
                claimed.insert(baseOutput.path)
            case .rename:
                if !exists {
                    claimed.insert(baseOutput.path)
                } else {
                    let dir = baseOutput.deletingLastPathComponent()
                    let stem = baseOutput.deletingPathExtension().lastPathComponent
                    var n = 1
                    while true {
                        let cand = dir.appendingPathComponent("\(stem)_\(n).mp4")
                        if !fm.fileExists(atPath: cand.path) && !claimed.contains(cand.path) {
                            finalOut = cand
                            claimed.insert(cand.path)
                            break
                        }
                        n += 1
                    }
                }
            }

            let newStatus: JobStatus = {
                switch job.status {
                case .pending, .skipped:
                    return shouldSkip ? .skipped : .pending
                default:
                    return job.status
                }
            }()

            job = ConversionJob(
                id: job.id,
                inputURL: job.inputURL,
                relativeSubpath: job.relativeSubpath,
                outputURL: finalOut,
                mediaInfo: job.mediaInfo,
                status: newStatus
            )
            updated.append(job)
        }

        lock.lock()
        if !running {
            jobs = updated
        }
        lock.unlock()
    }

    public func pause() {
        lock.lock()
        currentControl?.pause()
        lock.unlock()
    }

    public func resume() {
        lock.lock()
        currentControl?.resume()
        lock.unlock()
    }

    public func cancel() {
        lock.lock()
        currentControl?.cancel()
        lock.unlock()
    }

    public func start(
        settings: ConversionSettings,
        onUpdate: @escaping (BatchProgress) -> Void,
        onFinished: @escaping (BatchProgress) -> Void
    ) {
        lock.lock()
        if running {
            lock.unlock()
            return
        }
        running = true
        let control = TranscodeControl()
        currentControl = control
        for i in jobs.indices {
            switch jobs[i].status {
            case .failed, .cancelled:
                jobs[i].status = .pending
            default:
                break
            }
        }
        let totalCount = jobs.count
        lock.unlock()

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }

            for idx in 0..<totalCount {
                if control.isCancelled {
                    self.lock.lock()
                    if self.jobs[idx].status == .pending {
                        self.jobs[idx].status = .cancelled
                    }
                    self.lock.unlock()
                    continue
                }

                self.lock.lock()
                let job = self.jobs[idx]
                self.lock.unlock()

                if case .skipped = job.status {
                    onUpdate(self.snapshotProgress(currentIndex: idx, totalCount: totalCount))
                    continue
                }
                if case .completed = job.status {
                    onUpdate(self.snapshotProgress(currentIndex: idx, totalCount: totalCount))
                    continue
                }

                let resolved = MediaAnalyzer.resolve(settings: settings, for: job.mediaInfo)
                self.setStatus(at: idx, status: .running(fraction: 0.0, speedX: 0.0, etaSec: 0.0))
                onUpdate(self.snapshotProgress(currentIndex: idx, totalCount: totalCount))

                do {
                    try MP4Transcoder.transcode(
                        inputURL: job.inputURL,
                        outputURL: job.outputURL,
                        info: job.mediaInfo,
                        resolved: resolved,
                        control: control
                    ) { p in
                        self.setStatus(
                            at: idx,
                            status: .running(
                                fraction: p.fractionCompleted,
                                speedX: p.speedMultiplier,
                                etaSec: p.etaSeconds
                            )
                        )
                        onUpdate(self.snapshotProgress(currentIndex: idx, totalCount: totalCount))
                    }
                    self.setStatus(at: idx, status: .completed)
                } catch MP4TranscoderError.cancelled {
                    self.setStatus(at: idx, status: .cancelled)
                } catch {
                    self.setStatus(at: idx, status: .failed(error.localizedDescription))
                }
                onUpdate(self.snapshotProgress(currentIndex: idx, totalCount: totalCount))
            }

            self.lock.lock()
            self.running = false
            self.currentControl = nil
            self.lock.unlock()

            onFinished(self.snapshotProgress(currentIndex: max(0, totalCount - 1), totalCount: totalCount))
        }
    }

    private func setStatus(at index: Int, status: JobStatus) {
        lock.lock()
        if index >= 0 && index < jobs.count {
            jobs[index].status = status
        }
        lock.unlock()
    }

    private func snapshotProgress(currentIndex: Int, totalCount: Int) -> BatchProgress {
        lock.lock()
        let copy = jobs
        let isRun = running
        let isPau = currentControl?.isPaused ?? false
        lock.unlock()

        var sumFrac = 0.0
        for j in copy {
            switch j.status {
            case .completed, .skipped, .failed, .cancelled:
                sumFrac += 1.0
            case .running(let frac, _, _):
                sumFrac += frac
            case .pending:
                break
            }
        }
        let overall = totalCount > 0 ? min(1.0, sumFrac / Double(totalCount)) : 0.0
        return BatchProgress(
            jobs: copy,
            currentIndex: currentIndex,
            overallFraction: overall,
            isRunning: isRun,
            isPaused: isPau
        )
    }
}
