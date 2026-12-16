import AppKit
import MacDVConverter

final class ConverterViewController: NSViewController, NSTableViewDataSource, NSTableViewDelegate {
    private let presetManager = PresetManager()
    private let queue = BatchConversionQueue()

    private var currentSettings = PresetManager.builtInPresets[0].settings
    private var mirrorRootURL: URL = {
        let movies = FileManager.default.urls(for: .moviesDirectory, in: .userDomainMask).first
        return (movies ?? URL(fileURLWithPath: NSHomeDirectory() + "/Movies")).appendingPathComponent("MacDV_MP4")
    }()
    private var jobsSnapshot: [ConversionJob] = []

    // Top bar
    private let addFilesBtn = NSButton(title: "Add Files...", target: nil, action: nil)
    private let addFolderBtn = NSButton(title: "Add Folder...", target: nil, action: nil)
    private let removeBtn = NSButton(title: "Remove", target: nil, action: nil)
    private let clearBtn = NSButton(title: "Clear", target: nil, action: nil)
    private let recursiveCheck = NSButton(checkboxWithTitle: "Include subfolders (Recursive)", target: nil, action: nil)

    // Queue table
    private let tableView = NSTableView()

    // Output & conflict controls
    private let destModePopup = NSPopUpButton()
    private let destPathField = NSTextField()
    private let destChooseBtn = NSButton(title: "Choose...", target: nil, action: nil)
    private let conflictPopup = NSPopUpButton()

    // Presets
    private let presetPopup = NSPopUpButton()
    private let savePresetBtn = NSButton(title: "+ Save", target: nil, action: nil)
    private let renamePresetBtn = NSButton(title: "Rename", target: nil, action: nil)
    private let deletePresetBtn = NSButton(title: "Delete", target: nil, action: nil)

    // Settings
    private let deinterlacePopup = NSPopUpButton()
    private let codecPopup = NSPopUpButton()
    private let aspectPopup = NSPopUpButton()
    private let videoBitrateField = NSTextField()
    private let audioBitratePopup = NSPopUpButton()
    private let autoSummaryLabel = NSTextField(labelWithString: "Add .avi or .dv files (or drop them above) to preview auto-detected parameters.")

    // Bottom bar
    private let progressBar = NSProgressIndicator()
    private let progressLabel = NSTextField(labelWithString: "Ready")
    private let convertBtn = NSButton(title: "Convert", target: nil, action: nil)
    private let pauseBtn = NSButton(title: "Pause", target: nil, action: nil)
    private let cancelBtn = NSButton(title: "Cancel", target: nil, action: nil)
    private let revealBtn = NSButton(title: "Reveal in Finder", target: nil, action: nil)

    override func loadView() {
        view = NSView(frame: NSRect(x: 0, y: 0, width: 760, height: 600))
        setupUI()
        updateDestinationControls()
        reloadPresetPopup(selecting: PresetManager.builtInPresets[0].name)
        applySettingsToControls()
        updateControlsState(running: false, paused: false)
    }

    func enqueueFiles(_ urls: [URL]) {
        guard !urls.isEmpty else { return }
        let scanned = FolderScanner.scan(
            inputs: urls,
            recursive: (recursiveCheck.state == .on),
            destination: currentDestination(),
            conflictPolicy: currentConflictPolicy()
        )
        _ = queue.addScannedFiles(scanned)
        refreshJobsTable()
    }

    private func setupUI() {
        // 1. Top file controls
        addFilesBtn.target = self; addFilesBtn.action = #selector(addFilesTapped)
        addFolderBtn.target = self; addFolderBtn.action = #selector(addFolderTapped)
        removeBtn.target = self; removeBtn.action = #selector(removeTapped)
        clearBtn.target = self; clearBtn.action = #selector(clearTapped)
        recursiveCheck.state = .on

        let spacerTop = NSView()
        spacerTop.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let topRow = NSStackView(views: [addFilesBtn, addFolderBtn, removeBtn, clearBtn, spacerTop, recursiveCheck])
        topRow.orientation = .horizontal
        topRow.spacing = 8
        topRow.translatesAutoresizingMaskIntoConstraints = false

        // 2. Table view
        let cols: [(String, String, CGFloat)] = [
            ("file", "File", 190),
            ("source", "Source", 180),
            ("target", "Output Settings", 210),
            ("status", "Status", 130),
        ]
        for (id, title, w) in cols {
            let col = NSTableColumn(identifier: NSUserInterfaceItemIdentifier(id))
            col.title = title
            col.width = w
            col.minWidth = 80
            tableView.addTableColumn(col)
        }
        tableView.usesAlternatingRowBackgroundColors = true
        tableView.allowsMultipleSelection = true
        tableView.dataSource = self
        tableView.delegate = self
        tableView.registerForDraggedTypes([.fileURL])

        let scrollView = NSScrollView()
        scrollView.hasVerticalScroller = true
        scrollView.hasHorizontalScroller = true
        scrollView.borderType = .bezelBorder
        scrollView.documentView = tableView
        scrollView.translatesAutoresizingMaskIntoConstraints = false

        // 3. Output destination & conflict
        destModePopup.addItems(withTitles: [
            "Next to originals",
            "Mirror folder tree in...",
        ])
        destModePopup.target = self
        destModePopup.action = #selector(destinationChanged)

        destPathField.isEditable = false
        destPathField.usesSingleLineMode = true
        destPathField.maximumNumberOfLines = 1
        destPathField.lineBreakMode = .byTruncatingMiddle
        destPathField.stringValue = mirrorRootURL.path
        destPathField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        destChooseBtn.target = self
        destChooseBtn.action = #selector(chooseOutputRootTapped)

        for p in ConflictPolicy.allCases {
            conflictPopup.addItem(withTitle: p.displayName)
        }
        conflictPopup.selectItem(at: 2) // Auto-rename default
        conflictPopup.target = self
        conflictPopup.action = #selector(destinationChanged)

        let outRow = NSStackView(views: [
            NSTextField(labelWithString: "Output:"),
            destModePopup,
            destPathField,
            destChooseBtn,
            NSTextField(labelWithString: "On exists:"),
            conflictPopup,
        ])
        outRow.orientation = .horizontal
        outRow.spacing = 8
        outRow.translatesAutoresizingMaskIntoConstraints = false

        // 4. Presets row
        presetPopup.target = self
        presetPopup.action = #selector(presetSelected)
        savePresetBtn.target = self; savePresetBtn.action = #selector(savePresetTapped)
        renamePresetBtn.target = self; renamePresetBtn.action = #selector(renamePresetTapped)
        deletePresetBtn.target = self; deletePresetBtn.action = #selector(deletePresetTapped)

        let presetSpacer = NSView()
        presetSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let presetRow = NSStackView(views: [
            NSTextField(labelWithString: "Preset:"),
            presetPopup,
            savePresetBtn,
            renamePresetBtn,
            deletePresetBtn,
            presetSpacer,
        ])
        presetRow.orientation = .horizontal
        presetRow.spacing = 8
        presetRow.translatesAutoresizingMaskIntoConstraints = false

        // 5. Settings grid
        for d in DeinterlaceMode.allCases { deinterlacePopup.addItem(withTitle: d.displayName) }
        for c in VideoCodecOption.allCases { codecPopup.addItem(withTitle: c.displayName) }
        for a in AspectRatioOption.allCases { aspectPopup.addItem(withTitle: a.displayName) }
        for ab in [128, 192, 256, 320] { audioBitratePopup.addItem(withTitle: "\(ab) kbps") }

        deinterlacePopup.target = self; deinterlacePopup.action = #selector(settingChanged)
        codecPopup.target = self; codecPopup.action = #selector(settingChanged)
        aspectPopup.target = self; aspectPopup.action = #selector(settingChanged)
        audioBitratePopup.target = self; audioBitratePopup.action = #selector(settingChanged)
        videoBitrateField.placeholderString = "Auto"
        videoBitrateField.widthAnchor.constraint(equalToConstant: 80).isActive = true
        videoBitrateField.target = self; videoBitrateField.action = #selector(settingChanged)

        let settingsBox = NSBox()
        settingsBox.title = "Encoding Settings (Auto-detected with manual override)"
        settingsBox.translatesAutoresizingMaskIntoConstraints = false

        let grid = NSGridView(numberOfColumns: 4, rows: 3)
        grid.rowSpacing = 8
        grid.columnSpacing = 12
        grid.translatesAutoresizingMaskIntoConstraints = false

        grid.cell(atColumnIndex: 0, rowIndex: 0).contentView = NSTextField(labelWithString: "Deinterlace:")
        grid.cell(atColumnIndex: 1, rowIndex: 0).contentView = deinterlacePopup
        grid.cell(atColumnIndex: 2, rowIndex: 0).contentView = NSTextField(labelWithString: "Video Codec:")
        grid.cell(atColumnIndex: 3, rowIndex: 0).contentView = codecPopup

        grid.cell(atColumnIndex: 0, rowIndex: 1).contentView = NSTextField(labelWithString: "Aspect / Scale:")
        grid.cell(atColumnIndex: 1, rowIndex: 1).contentView = aspectPopup
        grid.cell(atColumnIndex: 2, rowIndex: 1).contentView = NSTextField(labelWithString: "Video Bitrate (Mbps):")
        grid.cell(atColumnIndex: 3, rowIndex: 1).contentView = videoBitrateField

        grid.cell(atColumnIndex: 0, rowIndex: 2).contentView = NSTextField(labelWithString: "Audio (48k AAC):")
        grid.cell(atColumnIndex: 1, rowIndex: 2).contentView = audioBitratePopup
        grid.cell(atColumnIndex: 2, rowIndex: 2).contentView = NSView()
        grid.cell(atColumnIndex: 3, rowIndex: 2).contentView = NSView()

        autoSummaryLabel.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
        autoSummaryLabel.textColor = .secondaryLabelColor
        autoSummaryLabel.lineBreakMode = .byTruncatingMiddle
        autoSummaryLabel.translatesAutoresizingMaskIntoConstraints = false

        if let boxContent = settingsBox.contentView {
            boxContent.addSubview(grid)
            boxContent.addSubview(autoSummaryLabel)
            NSLayoutConstraint.activate([
                grid.topAnchor.constraint(equalTo: boxContent.topAnchor, constant: 8),
                grid.leadingAnchor.constraint(equalTo: boxContent.leadingAnchor, constant: 10),
                grid.trailingAnchor.constraint(lessThanOrEqualTo: boxContent.trailingAnchor, constant: -10),

                autoSummaryLabel.topAnchor.constraint(equalTo: grid.bottomAnchor, constant: 8),
                autoSummaryLabel.leadingAnchor.constraint(equalTo: boxContent.leadingAnchor, constant: 10),
                autoSummaryLabel.trailingAnchor.constraint(equalTo: boxContent.trailingAnchor, constant: -10),
                autoSummaryLabel.bottomAnchor.constraint(equalTo: boxContent.bottomAnchor, constant: -8),
            ])
        }

        // 6. Progress & bottom controls
        progressBar.isIndeterminate = false
        progressBar.minValue = 0
        progressBar.maxValue = 100
        progressBar.doubleValue = 0
        progressBar.translatesAutoresizingMaskIntoConstraints = false

        progressLabel.font = NSFont.monospacedSystemFont(ofSize: 11, weight: .regular)
        progressLabel.lineBreakMode = .byTruncatingMiddle

        convertBtn.bezelStyle = .rounded
        convertBtn.target = self; convertBtn.action = #selector(convertTapped)
        pauseBtn.target = self; pauseBtn.action = #selector(pauseTapped)
        cancelBtn.target = self; cancelBtn.action = #selector(cancelTapped)
        revealBtn.target = self; revealBtn.action = #selector(revealTapped)

        let botSpacer = NSView()
        botSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let botRow = NSStackView(views: [progressLabel, botSpacer, revealBtn, cancelBtn, pauseBtn, convertBtn])
        botRow.orientation = .horizontal
        botRow.spacing = 8
        botRow.translatesAutoresizingMaskIntoConstraints = false

        view.addSubview(topRow)
        view.addSubview(scrollView)
        view.addSubview(outRow)
        view.addSubview(presetRow)
        view.addSubview(settingsBox)
        view.addSubview(progressBar)
        view.addSubview(botRow)

        NSLayoutConstraint.activate([
            topRow.topAnchor.constraint(equalTo: view.topAnchor, constant: 12),
            topRow.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            topRow.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),

            scrollView.topAnchor.constraint(equalTo: topRow.bottomAnchor, constant: 8),
            scrollView.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            scrollView.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),
            scrollView.heightAnchor.constraint(greaterThanOrEqualToConstant: 150),

            outRow.topAnchor.constraint(equalTo: scrollView.bottomAnchor, constant: 10),
            outRow.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            outRow.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),

            presetRow.topAnchor.constraint(equalTo: outRow.bottomAnchor, constant: 8),
            presetRow.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            presetRow.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),

            settingsBox.topAnchor.constraint(equalTo: presetRow.bottomAnchor, constant: 8),
            settingsBox.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            settingsBox.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),

            progressBar.topAnchor.constraint(equalTo: settingsBox.bottomAnchor, constant: 10),
            progressBar.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            progressBar.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),

            botRow.topAnchor.constraint(equalTo: progressBar.bottomAnchor, constant: 8),
            botRow.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 12),
            botRow.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -12),
            botRow.bottomAnchor.constraint(equalTo: view.bottomAnchor, constant: -12),
        ])
    }

    private func currentDestination() -> OutputDestination {
        if destModePopup.indexOfSelectedItem == 1 {
            return .mirrorTree(mirrorRootURL)
        }
        return .nextToOriginals
    }

    private func currentConflictPolicy() -> ConflictPolicy {
        let idx = conflictPopup.indexOfSelectedItem
        let all = ConflictPolicy.allCases
        return (idx >= 0 && idx < all.count) ? all[idx] : .rename
    }

    private func refreshJobsTable() {
        jobsSnapshot = queue.currentJobs()
        tableView.reloadData()
        updateAutoSummary()
        updateDestinationControls()
    }

    private func updateDestinationControls() {
        let isMirror = (destModePopup.indexOfSelectedItem == 1)
        destPathField.isHidden = !isMirror
        destChooseBtn.isHidden = !isMirror
    }

    private func reloadPresetPopup(selecting name: String?) {
        presetPopup.removeAllItems()
        let all = presetManager.allPresets
        for p in all {
            presetPopup.addItem(withTitle: p.isBuiltIn ? p.name : "\(p.name) (User)")
        }
        if let target = name, let idx = all.firstIndex(where: { $0.name == target }) {
            presetPopup.selectItem(at: idx)
        } else if !all.isEmpty {
            presetPopup.selectItem(at: 0)
        }
        updatePresetButtons()
    }

    private func selectedPreset() -> ConversionPreset? {
        let idx = presetPopup.indexOfSelectedItem
        let all = presetManager.allPresets
        guard idx >= 0 && idx < all.count else { return nil }
        return all[idx]
    }

    private func updatePresetButtons() {
        let isUser = (selectedPreset()?.isBuiltIn == false)
        let idle = !queue.isRunning
        renamePresetBtn.isEnabled = idle && isUser
        deletePresetBtn.isEnabled = idle && isUser
    }

    private func applySettingsToControls() {
        if let dIdx = DeinterlaceMode.allCases.firstIndex(of: currentSettings.deinterlace) {
            deinterlacePopup.selectItem(at: dIdx)
        }
        if let cIdx = VideoCodecOption.allCases.firstIndex(of: currentSettings.codec) {
            codecPopup.selectItem(at: cIdx)
        }
        if let aIdx = AspectRatioOption.allCases.firstIndex(of: currentSettings.aspect) {
            aspectPopup.selectItem(at: aIdx)
        }
        if let br = currentSettings.videoBitrateMbps {
            videoBitrateField.stringValue = String(format: "%.1f", br)
        } else {
            videoBitrateField.stringValue = ""
        }
        if let abIdx = [128, 192, 256, 320].firstIndex(of: currentSettings.audioBitrateKbps) {
            audioBitratePopup.selectItem(at: abIdx)
        }
        updateAutoSummary()
    }

    private func readControlsIntoSettings() {
        let dIdx = deinterlacePopup.indexOfSelectedItem
        if dIdx >= 0 && dIdx < DeinterlaceMode.allCases.count {
            currentSettings.deinterlace = DeinterlaceMode.allCases[dIdx]
        }
        let cIdx = codecPopup.indexOfSelectedItem
        if cIdx >= 0 && cIdx < VideoCodecOption.allCases.count {
            currentSettings.codec = VideoCodecOption.allCases[cIdx]
        }
        let aIdx = aspectPopup.indexOfSelectedItem
        if aIdx >= 0 && aIdx < AspectRatioOption.allCases.count {
            currentSettings.aspect = AspectRatioOption.allCases[aIdx]
        }
        let brText = videoBitrateField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if brText.isEmpty || brText.lowercased() == "auto" {
            currentSettings.videoBitrateMbps = nil
        } else if let val = Double(brText), val > 0 {
            currentSettings.videoBitrateMbps = val
        }
        let abValues = [128, 192, 256, 320]
        let abIdx = audioBitratePopup.indexOfSelectedItem
        if abIdx >= 0 && abIdx < abValues.count {
            currentSettings.audioBitrateKbps = abValues[abIdx]
        }
    }

    private func updateAutoSummary() {
        let sel = tableView.selectedRow
        let sampleJob: ConversionJob? = (sel >= 0 && sel < jobsSnapshot.count)
            ? jobsSnapshot[sel]
            : jobsSnapshot.first

        guard let job = sampleJob else {
            let hw = MediaAnalyzer.isHardwareHEVCEncoderAvailable() ? "Hardware HEVC available" : "H.264 fallback"
            autoSummaryLabel.stringValue = "Add .avi or .dv files (or drop them above). Engine: Apple Silicon \(hw)."
            return
        }
        let res = MediaAnalyzer.resolve(settings: currentSettings, for: job.mediaInfo)
        autoSummaryLabel.stringValue = "Auto/Resolved for \(job.inputURL.lastPathComponent): \(res.summaryLine)"
    }

    private func updateControlsState(running: Bool, paused: Bool) {
        addFilesBtn.isEnabled = !running
        addFolderBtn.isEnabled = !running
        removeBtn.isEnabled = !running
        clearBtn.isEnabled = !running
        recursiveCheck.isEnabled = !running
        destModePopup.isEnabled = !running
        destChooseBtn.isEnabled = !running
        conflictPopup.isEnabled = !running
        presetPopup.isEnabled = !running
        savePresetBtn.isEnabled = !running
        deinterlacePopup.isEnabled = !running
        codecPopup.isEnabled = !running
        aspectPopup.isEnabled = !running
        videoBitrateField.isEnabled = !running
        audioBitratePopup.isEnabled = !running

        convertBtn.isEnabled = !running && !jobsSnapshot.isEmpty
        pauseBtn.isEnabled = running
        pauseBtn.title = paused ? "Resume" : "Pause"
        cancelBtn.isEnabled = running
        revealBtn.isEnabled = !jobsSnapshot.isEmpty
        updatePresetButtons()
    }

    // MARK: - NSTableViewDataSource / Delegate

    func numberOfRows(in tableView: NSTableView) -> Int {
        jobsSnapshot.count
    }

    func tableView(_ tableView: NSTableView, viewFor tableColumn: NSTableColumn?, row: Int) -> NSView? {
        guard row >= 0 && row < jobsSnapshot.count, let col = tableColumn else { return nil }
        let job = jobsSnapshot[row]
        let id = col.identifier

        let cell = (tableView.makeView(withIdentifier: id, owner: self) as? NSTableCellView) ?? {
            let c = NSTableCellView()
            c.identifier = id
            let tf = NSTextField(labelWithString: "")
            tf.lineBreakMode = .byTruncatingMiddle
            tf.translatesAutoresizingMaskIntoConstraints = false
            c.addSubview(tf)
            c.textField = tf
            NSLayoutConstraint.activate([
                tf.leadingAnchor.constraint(equalTo: c.leadingAnchor, constant: 4),
                tf.trailingAnchor.constraint(equalTo: c.trailingAnchor, constant: -4),
                tf.centerYAnchor.constraint(equalTo: c.centerYAnchor),
            ])
            return c
        }()

        switch id.rawValue {
        case "file":
            cell.textField?.stringValue = job.relativeSubpath
        case "source":
            cell.textField?.stringValue = job.mediaInfo.shortSummary
        case "target":
            let res = MediaAnalyzer.resolve(settings: currentSettings, for: job.mediaInfo)
            cell.textField?.stringValue = res.summaryLine
        case "status":
            cell.textField?.stringValue = job.status.displayText
        default:
            break
        }
        return cell
    }

    func tableViewSelectionDidChange(_ notification: Notification) {
        updateAutoSummary()
    }

    func tableView(
        _ tableView: NSTableView,
        validateDrop info: NSDraggingInfo,
        proposedRow row: Int,
        proposedDropOperation dropOperation: NSTableView.DropOperation
    ) -> NSDragOperation {
        guard !queue.isRunning else { return [] }
        return .copy
    }

    func tableView(
        _ tableView: NSTableView,
        acceptDrop info: NSDraggingInfo,
        row: Int,
        dropOperation: NSTableView.DropOperation
    ) -> Bool {
        guard !queue.isRunning else { return false }
        let pb = info.draggingPasteboard
        let urls = (pb.readObjects(forClasses: [NSURL.self], options: [.urlReadingFileURLsOnly: true]) as? [URL]) ?? []
        enqueueFiles(urls)
        updateControlsState(running: false, paused: false)
        return !urls.isEmpty
    }

    // MARK: - Actions

    @objc private func addFilesTapped() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        guard let win = view.window else { return }
        panel.beginSheetModal(for: win) { [weak self] resp in
            guard resp == .OK, let self = self else { return }
            self.enqueueFiles(panel.urls)
            self.updateControlsState(running: false, paused: false)
        }
    }

    @objc private func addFolderTapped() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = true
        guard let win = view.window else { return }
        panel.beginSheetModal(for: win) { [weak self] resp in
            guard resp == .OK, let self = self else { return }
            self.enqueueFiles(panel.urls)
            self.updateControlsState(running: false, paused: false)
        }
    }

    @objc private func removeTapped() {
        queue.removeJobs(at: tableView.selectedRowIndexes)
        refreshJobsTable()
        updateControlsState(running: false, paused: false)
    }

    @objc private func clearTapped() {
        queue.clear()
        refreshJobsTable()
        updateControlsState(running: false, paused: false)
    }

    @objc private func destinationChanged() {
        updateDestinationControls()
        queue.recalculateOutputs(destination: currentDestination(), conflictPolicy: currentConflictPolicy())
        refreshJobsTable()
    }

    @objc private func chooseOutputRootTapped() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.directoryURL = mirrorRootURL
        guard let win = view.window else { return }
        panel.beginSheetModal(for: win) { [weak self] resp in
            guard resp == .OK, let url = panel.url, let self = self else { return }
            self.mirrorRootURL = url
            self.destPathField.stringValue = url.path
            self.destinationChanged()
        }
    }

    @objc private func presetSelected() {
        guard let preset = selectedPreset() else { return }
        currentSettings = preset.settings
        applySettingsToControls()
        tableView.reloadData()
        updatePresetButtons()
    }

    @objc private func settingChanged() {
        readControlsIntoSettings()
        updateAutoSummary()
        tableView.reloadData()
    }

    @objc private func savePresetTapped() {
        readControlsIntoSettings()
        guard let name = promptForText(title: "Save Preset", message: "Enter a name for this preset:", initial: "My Preset") else {
            return
        }
        do {
            try presetManager.saveUserPreset(name: name, settings: currentSettings)
            reloadPresetPopup(selecting: name)
        } catch {
            showAlert(title: "Cannot Save Preset", message: error.localizedDescription)
        }
    }

    @objc private func renamePresetTapped() {
        guard let cur = selectedPreset(), !cur.isBuiltIn else { return }
        guard let newName = promptForText(title: "Rename Preset", message: "New name for '\(cur.name)':", initial: cur.name) else {
            return
        }
        do {
            try presetManager.renameUserPreset(from: cur.name, to: newName)
            reloadPresetPopup(selecting: newName)
        } catch {
            showAlert(title: "Cannot Rename Preset", message: error.localizedDescription)
        }
    }

    @objc private func deletePresetTapped() {
        guard let cur = selectedPreset(), !cur.isBuiltIn else { return }
        do {
            try presetManager.deleteUserPreset(named: cur.name)
            reloadPresetPopup(selecting: PresetManager.builtInPresets[0].name)
        } catch {
            showAlert(title: "Cannot Delete Preset", message: error.localizedDescription)
        }
    }

    @objc private func convertTapped() {
        readControlsIntoSettings()
        queue.recalculateOutputs(destination: currentDestination(), conflictPolicy: currentConflictPolicy())
        refreshJobsTable()
        guard !jobsSnapshot.isEmpty else { return }

        progressBar.doubleValue = 0
        progressLabel.stringValue = "Starting conversion..."
        updateControlsState(running: true, paused: false)

        queue.start(
            settings: currentSettings,
            onUpdate: { [weak self] prog in
                DispatchQueue.main.async {
                    guard let self = self else { return }
                    self.jobsSnapshot = prog.jobs
                    self.tableView.reloadData()
                    self.progressBar.doubleValue = prog.overallFraction * 100.0
                    if prog.currentIndex < prog.jobs.count {
                        let j = prog.jobs[prog.currentIndex]
                        self.progressLabel.stringValue = String(
                            format: "Overall %.0f%% — %@: %@",
                            prog.overallFraction * 100.0,
                            j.inputURL.lastPathComponent,
                            j.status.displayText
                        )
                    }
                    self.updateControlsState(running: prog.isRunning, paused: prog.isPaused)
                }
            },
            onFinished: { [weak self] prog in
                DispatchQueue.main.async {
                    guard let self = self else { return }
                    self.jobsSnapshot = prog.jobs
                    self.tableView.reloadData()
                    self.progressBar.doubleValue = prog.overallFraction * 100.0
                    let done = prog.jobs.filter { $0.status == .completed }.count
                    let fail = prog.jobs.filter { if case .failed = $0.status { return true }; return false }.count
                    self.progressLabel.stringValue = "Finished: \(done) converted, \(fail) failed"
                    self.updateControlsState(running: false, paused: false)
                }
            }
        )
    }

    @objc private func pauseTapped() {
        if queue.isPaused {
            queue.resume()
            updateControlsState(running: true, paused: false)
        } else {
            queue.pause()
            updateControlsState(running: true, paused: true)
        }
    }

    @objc private func cancelTapped() {
        queue.cancel()
        progressLabel.stringValue = "Cancelling..."
    }

    @objc private func revealTapped() {
        let sel = tableView.selectedRow
        let targetJob: ConversionJob? = (sel >= 0 && sel < jobsSnapshot.count)
            ? jobsSnapshot[sel]
            : jobsSnapshot.first
        guard let job = targetJob else { return }
        if FileManager.default.fileExists(atPath: job.outputURL.path) {
            NSWorkspace.shared.activateFileViewerSelecting([job.outputURL])
        } else {
            NSWorkspace.shared.activateFileViewerSelecting([job.outputURL.deletingLastPathComponent()])
        }
    }

    private func promptForText(title: String, message: String, initial: String) -> String? {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = message
        alert.addButton(withTitle: "OK")
        alert.addButton(withTitle: "Cancel")
        let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 260, height: 24))
        field.stringValue = initial
        alert.accessoryView = field
        alert.window.initialFirstResponder = field
        guard alert.runModal() == .alertFirstButtonReturn else { return nil }
        return field.stringValue
    }

    private func showAlert(title: String, message: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = message
        alert.alertStyle = .warning
        if let win = view.window {
            alert.beginSheetModal(for: win, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }
}
