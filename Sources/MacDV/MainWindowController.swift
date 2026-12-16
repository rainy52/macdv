import AppKit

final class MainWindowController: NSWindowController {
    private var config = AppConfig.load()
    private let engine = CaptureEngine()
    private var devices: [USBDeviceItem] = []
    private var statusTimer: Timer?
    private var activeConfigWC: ConfigWindowController?

    private let devicePopup = NSPopUpButton()
    private let refreshButton = NSButton(title: "Refresh", target: nil, action: nil)

    private let folderField = NSTextField()
    private let chooseButton = NSButton(title: "Choose...", target: nil, action: nil)
    private let prefixField = NSTextField()

    private let previewView = DVPreviewView()

    private let captureButton = NSButton(title: "Capture", target: nil, action: nil)
    private let previewCheck = NSButton(checkboxWithTitle: "Preview", target: nil, action: nil)
    private let configButton = NSButton(title: "Config...", target: nil, action: nil)

    private let statusLine1 = NSTextField(labelWithString: "Frames: 0 | Dropped: 0 | Buffer: 0%")
    private let statusLine2 = NSTextField(labelWithString: "TC: --:--:--:-- | Rec: ----/--/-- --:--:-- | Format: ---")
    private let statusLine3 = NSTextField(labelWithString: "File: — (0.0 MB) | Clips: 0")
    private let bufferBar = NSProgressIndicator()

    init() {
        let win = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 620, height: 560),
            styleMask: [.titled, .closable, .miniaturizable, .resizable],
            backing: .buffered,
            defer: false
        )
        win.title = "MacDV"
        win.minSize = NSSize(width: 500, height: 440)
        win.center()
        super.init(window: win)

        setupUI()
        applyConfigToUI()
        refreshDevices()
        updateUIState(running: false)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    func stopIfRunning() {
        statusTimer?.invalidate()
        statusTimer = nil
        engine.stop()
    }

    private func setupUI() {
        guard let content = window?.contentView else { return }

        // Top row: Device + Refresh
        let devLabel = NSTextField(labelWithString: "Device:")
        devLabel.setContentHuggingPriority(.required, for: .horizontal)
        devicePopup.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        refreshButton.target = self
        refreshButton.action = #selector(refreshTapped)
        refreshButton.setContentHuggingPriority(.required, for: .horizontal)

        let devRow = NSStackView(views: [devLabel, devicePopup, refreshButton])
        devRow.orientation = .horizontal
        devRow.spacing = 8
        devRow.translatesAutoresizingMaskIntoConstraints = false

        // Second row: Folder + Choose + Prefix
        let folderLabel = NSTextField(labelWithString: "Folder:")
        folderLabel.setContentHuggingPriority(.required, for: .horizontal)
        folderField.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        chooseButton.target = self
        chooseButton.action = #selector(chooseFolderTapped)
        chooseButton.setContentHuggingPriority(.required, for: .horizontal)

        let prefixLabel = NSTextField(labelWithString: "Prefix:")
        prefixLabel.setContentHuggingPriority(.required, for: .horizontal)
        prefixField.widthAnchor.constraint(equalToConstant: 90).isActive = true

        let outRow = NSStackView(views: [folderLabel, folderField, chooseButton, prefixLabel, prefixField])
        outRow.orientation = .horizontal
        outRow.spacing = 8
        outRow.translatesAutoresizingMaskIntoConstraints = false

        // Preview container
        let previewContainer = NSView()
        previewContainer.wantsLayer = true
        previewContainer.layer?.backgroundColor = NSColor.black.cgColor
        previewContainer.layer?.borderColor = NSColor.separatorColor.cgColor
        previewContainer.layer?.borderWidth = 1.0
        previewContainer.translatesAutoresizingMaskIntoConstraints = false

        previewView.translatesAutoresizingMaskIntoConstraints = false
        previewContainer.addSubview(previewView)
        NSLayoutConstraint.activate([
            previewView.topAnchor.constraint(equalTo: previewContainer.topAnchor),
            previewView.bottomAnchor.constraint(equalTo: previewContainer.bottomAnchor),
            previewView.leadingAnchor.constraint(equalTo: previewContainer.leadingAnchor),
            previewView.trailingAnchor.constraint(equalTo: previewContainer.trailingAnchor),
        ])

        // Control row: Capture/Stop + Preview checkbox + Config...
        captureButton.target = self
        captureButton.action = #selector(captureTapped)
        captureButton.bezelStyle = .rounded
        captureButton.keyEquivalent = "\r"
        captureButton.widthAnchor.constraint(greaterThanOrEqualToConstant: 100).isActive = true

        previewCheck.target = self
        previewCheck.action = #selector(previewToggled)

        configButton.target = self
        configButton.action = #selector(configTapped)

        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)

        let ctrlRow = NSStackView(views: [captureButton, previewCheck, spacer, configButton])
        ctrlRow.orientation = .horizontal
        ctrlRow.spacing = 12
        ctrlRow.translatesAutoresizingMaskIntoConstraints = false

        // Status box
        let monoFont = NSFont.monospacedSystemFont(ofSize: 11.5, weight: .regular)
        for lbl in [statusLine1, statusLine2, statusLine3] {
            lbl.font = monoFont
            lbl.lineBreakMode = .byTruncatingMiddle
        }

        bufferBar.isIndeterminate = false
        bufferBar.minValue = 0
        bufferBar.maxValue = 100
        bufferBar.doubleValue = 0
        bufferBar.controlSize = .small
        bufferBar.widthAnchor.constraint(equalToConstant: 110).isActive = true

        let line1Row = NSStackView(views: [statusLine1, bufferBar])
        line1Row.orientation = .horizontal
        line1Row.spacing = 10

        let statusStack = NSStackView(views: [line1Row, statusLine2, statusLine3])
        statusStack.orientation = .vertical
        statusStack.alignment = .leading
        statusStack.spacing = 4
        statusStack.translatesAutoresizingMaskIntoConstraints = false

        let statusBox = NSBox()
        statusBox.titlePosition = .noTitle
        statusBox.translatesAutoresizingMaskIntoConstraints = false
        statusBox.contentView?.addSubview(statusStack)
        if let boxContent = statusBox.contentView {
            NSLayoutConstraint.activate([
                statusStack.topAnchor.constraint(equalTo: boxContent.topAnchor, constant: 6),
                statusStack.bottomAnchor.constraint(equalTo: boxContent.bottomAnchor, constant: -6),
                statusStack.leadingAnchor.constraint(equalTo: boxContent.leadingAnchor, constant: 8),
                statusStack.trailingAnchor.constraint(equalTo: boxContent.trailingAnchor, constant: -8),
            ])
        }

        content.addSubview(devRow)
        content.addSubview(outRow)
        content.addSubview(previewContainer)
        content.addSubview(ctrlRow)
        content.addSubview(statusBox)

        NSLayoutConstraint.activate([
            devRow.topAnchor.constraint(equalTo: content.topAnchor, constant: 14),
            devRow.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 14),
            devRow.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -14),

            outRow.topAnchor.constraint(equalTo: devRow.bottomAnchor, constant: 10),
            outRow.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 14),
            outRow.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -14),

            previewContainer.topAnchor.constraint(equalTo: outRow.bottomAnchor, constant: 12),
            previewContainer.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 14),
            previewContainer.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -14),
            previewContainer.heightAnchor.constraint(greaterThanOrEqualToConstant: 240),

            ctrlRow.topAnchor.constraint(equalTo: previewContainer.bottomAnchor, constant: 12),
            ctrlRow.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 14),
            ctrlRow.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -14),

            statusBox.topAnchor.constraint(equalTo: ctrlRow.bottomAnchor, constant: 10),
            statusBox.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 14),
            statusBox.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -14),
            statusBox.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -14),
        ])
    }

    private func applyConfigToUI() {
        folderField.stringValue = config.outputDir
        prefixField.stringValue = config.prefix
        previewCheck.state = config.previewEnabled ? .on : .off
    }

    private func syncFieldsIntoConfig() {
        let dir = folderField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        let pfx = prefixField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if !dir.isEmpty {
            config.outputDir = (dir as NSString).expandingTildeInPath
        }
        config.prefix = pfx.isEmpty ? "tape" : pfx
        config.previewEnabled = (previewCheck.state == .on)
        config.save()
    }

    private func refreshDevices() {
        let prevLocation = selectedLocationID()
        devices = CaptureEngine.listDevices()
        devicePopup.removeAllItems()

        if devices.isEmpty {
            devicePopup.addItem(withTitle: "No USB devices found")
            devicePopup.isEnabled = false
            return
        }

        devicePopup.isEnabled = true
        for d in devices {
            devicePopup.addItem(withTitle: d.displayName)
        }

        if let prev = prevLocation, let idx = devices.firstIndex(where: { $0.locationID == prev }) {
            devicePopup.selectItem(at: idx)
        } else if let dvIdx = devices.firstIndex(where: { $0.hasDV }) {
            devicePopup.selectItem(at: dvIdx)
        } else if let vsIdx = devices.firstIndex(where: { $0.hasVS }) {
            devicePopup.selectItem(at: vsIdx)
        }
    }

    private func selectedLocationID() -> UInt32? {
        let idx = devicePopup.indexOfSelectedItem
        guard idx >= 0 && idx < devices.count else { return nil }
        return devices[idx].locationID
    }

    private func updateUIState(running: Bool) {
        captureButton.title = running ? "Stop" : "Capture"
        devicePopup.isEnabled = !running && !devices.isEmpty
        refreshButton.isEnabled = !running
        folderField.isEnabled = !running
        chooseButton.isEnabled = !running
        prefixField.isEnabled = !running
        configButton.isEnabled = !running
    }

    private func refreshStatusLabels() {
        let st = engine.currentStatus()
        let totalDrops = st.dropRing + st.dropBadSize + st.dropCorrupt + st.dropOverflow
        statusLine1.stringValue = String(
            format: "Frames: %llu (ok %llu) | Drops: %llu (r:%llu s:%llu c:%llu o:%llu) | Buf: %.0f%%",
            st.framesWritten, st.framesOK, totalDrops,
            st.dropRing, st.dropBadSize, st.dropCorrupt, st.dropOverflow,
            st.ringFillPercent
        )
        bufferBar.doubleValue = st.ringFillPercent

        statusLine2.stringValue = "TC: \(st.timecodeText) | Rec: \(st.recDateTimeText) | \(st.standardText) \(st.aspectText) \(st.audioText)"

        let mb = Double(st.currentFileBytes) / (1024.0 * 1024.0)
        statusLine3.stringValue = String(
            format: "File: %@ (%.1f MB) | Clips: %llu",
            st.currentFileName, mb, st.filesCreated
        )
    }

    @objc private func refreshTapped() {
        refreshDevices()
    }

    @objc private func chooseFolderTapped() {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        let current = folderField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if !current.isEmpty {
            panel.directoryURL = URL(fileURLWithPath: (current as NSString).expandingTildeInPath)
        }
        guard let win = window else { return }
        panel.beginSheetModal(for: win) { [weak self] resp in
            guard resp == .OK, let url = panel.url, let self = self else { return }
            self.folderField.stringValue = url.path
            self.syncFieldsIntoConfig()
        }
    }

    @objc private func previewToggled() {
        let enabled = (previewCheck.state == .on)
        config.previewEnabled = enabled
        config.save()
        engine.setPreviewEnabled(enabled)
        if !enabled {
            previewView.reset()
        }
    }

    @objc private func configTapped() {
        syncFieldsIntoConfig()
        let wc = ConfigWindowController(config: config) { [weak self] updated in
            self?.config = updated
            updated.save()
        }
        activeConfigWC = wc
        if let parent = window, let sheet = wc.window {
            parent.beginSheet(sheet) { [weak self] _ in
                self?.activeConfigWC = nil
            }
        }
    }

    @objc private func captureTapped() {
        if engine.currentStatus().isRunning {
            stopCapture()
        } else {
            startCapture()
        }
    }

    private func startCapture() {
        syncFieldsIntoConfig()
        guard let locID = selectedLocationID() else {
            showAlert(title: "No Device Selected", message: "Connect Panasonic NV-GS320 in VCR/Play mode and click Refresh.")
            return
        }

        previewView.reset()
        do {
            try engine.start(
                locationID: locID,
                config: config,
                onPreviewFrame: { [weak self] data, isPAL, is16x9 in
                    guard let self = self, self.previewCheck.state == .on else { return }
                    self.previewView.enqueueDVFrame(data, isPAL: isPAL, is16x9: is16x9)
                },
                onUnexpectedStop: { [weak self] errMsg in
                    guard let self = self else { return }
                    self.statusTimer?.invalidate()
                    self.statusTimer = nil
                    self.refreshStatusLabels()
                    self.updateUIState(running: false)
                    if let msg = errMsg {
                        self.showAlert(title: "Capture Stopped", message: msg)
                    }
                }
            )
            updateUIState(running: true)
            statusTimer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
                self?.refreshStatusLabels()
            }
        } catch {
            showAlert(title: "Cannot Start Capture", message: error.localizedDescription)
        }
    }

    private func stopCapture() {
        statusTimer?.invalidate()
        statusTimer = nil
        engine.stop()
        refreshStatusLabels()
        updateUIState(running: false)
    }

    private func showAlert(title: String, message: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = message
        alert.alertStyle = .warning
        if let win = window {
            alert.beginSheetModal(for: win, completionHandler: nil)
        } else {
            alert.runModal()
        }
    }
}
