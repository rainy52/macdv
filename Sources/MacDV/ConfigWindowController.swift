import AppKit

final class ConfigWindowController: NSWindowController {
    private var config: AppConfig
    private let onSave: (AppConfig) -> Void

    private let discontinuityField = NSTextField()
    private let maxFramesField = NSTextField()
    private let aviTypePopup = NSPopUpButton()
    private let fourccPopup = NSPopUpButton()

    init(config: AppConfig, onSave: @escaping (AppConfig) -> Void) {
        self.config = config
        self.onSave = onSave

        let panel = NSPanel(
            contentRect: NSRect(x: 0, y: 0, width: 420, height: 220),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        panel.title = "MacDV Config"
        panel.isFloatingPanel = false
        super.init(window: panel)
        setupUI()
        populate()
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    private func setupUI() {
        guard let content = window?.contentView else { return }

        let grid = NSGridView(numberOfColumns: 2, rows: 4)
        grid.translatesAutoresizingMaskIntoConstraints = false
        grid.rowSpacing = 12
        grid.columnSpacing = 12
        grid.column(at: 0).xPlacement = .trailing
        grid.column(at: 1).xPlacement = .fill

        discontinuityField.placeholderString = "1 (0 = single file)"
        maxFramesField.placeholderString = "0 (unlimited)"

        aviTypePopup.addItems(withTitles: [
            "Type-2 AVI (vids + auds PCM)",
            "Type-1 AVI (ivas)",
        ])

        fourccPopup.addItems(withTitles: [
            "dvsd (Premiere Pro / DaVinci Resolve / VLC)",
            "dvcp / dvc  (QuickTime Player)",
        ])

        let rows: [(String, NSView)] = [
            ("Discontinuity threshold (sec):", discontinuityField),
            ("Max AVI size (frames):", maxFramesField),
            ("AVI Format:", aviTypePopup),
            ("Video FourCC:", fourccPopup),
        ]

        for (rIdx, item) in rows.enumerated() {
            let lbl = NSTextField(labelWithString: item.0)
            lbl.alignment = .right
            grid.cell(atColumnIndex: 0, rowIndex: rIdx).contentView = lbl
            grid.cell(atColumnIndex: 1, rowIndex: rIdx).contentView = item.1
        }

        let cancelBtn = NSButton(title: "Cancel", target: self, action: #selector(cancelTapped))
        cancelBtn.keyEquivalent = "\u{1b}"
        let saveBtn = NSButton(title: "Save", target: self, action: #selector(saveTapped))
        saveBtn.keyEquivalent = "\r"
        saveBtn.bezelStyle = .rounded

        let btnStack = NSStackView(views: [cancelBtn, saveBtn])
        btnStack.orientation = .horizontal
        btnStack.spacing = 10
        btnStack.translatesAutoresizingMaskIntoConstraints = false

        content.addSubview(grid)
        content.addSubview(btnStack)

        NSLayoutConstraint.activate([
            grid.topAnchor.constraint(equalTo: content.topAnchor, constant: 18),
            grid.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 18),
            grid.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -18),

            btnStack.topAnchor.constraint(equalTo: grid.bottomAnchor, constant: 18),
            btnStack.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -18),
            btnStack.bottomAnchor.constraint(equalTo: content.bottomAnchor, constant: -16),
        ])
    }

    private func populate() {
        discontinuityField.stringValue = "\(config.discontinuitySec)"
        maxFramesField.stringValue = "\(config.maxFrames)"
        aviTypePopup.selectItem(at: (config.aviType == 1) ? 1 : 0)
        fourccPopup.selectItem(at: config.qtCompat ? 1 : 0)
    }

    @objc private func cancelTapped() {
        if let parent = window?.sheetParent {
            parent.endSheet(window!, returnCode: .cancel)
        } else {
            close()
        }
    }

    @objc private func saveTapped() {
        let disc = max(0, Int(discontinuityField.stringValue.trimmingCharacters(in: .whitespaces)) ?? 1)
        let maxF = UInt64(max(0, Int64(maxFramesField.stringValue.trimmingCharacters(in: .whitespaces)) ?? 0))
        config.discontinuitySec = disc
        config.maxFrames = maxF
        config.aviType = (aviTypePopup.indexOfSelectedItem == 1) ? 1 : 2
        config.qtCompat = (fourccPopup.indexOfSelectedItem == 1)
        onSave(config)

        if let parent = window?.sheetParent {
            parent.endSheet(window!, returnCode: .OK)
        } else {
            close()
        }
    }
}
