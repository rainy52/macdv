#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

BUILD_FLAGS=(-c release --product MacDV)
if [[ "${MACDV_BUILD_SYSTEM:-}" == "native" ]] || [[ "${1:-}" == "--native" ]]; then
    BUILD_FLAGS+=(--build-system native --disable-sandbox)
fi

echo "==> Building MacDV (release)..."
swift build "${BUILD_FLAGS[@]}"

BIN_PATH=""
for cand in \
    ".build/arm64-apple-macosx/release/MacDV" \
    ".build/release/MacDV"
do
    if [[ -x "$cand" ]]; then
        BIN_PATH="$cand"
        break
    fi
done

if [[ -z "$BIN_PATH" ]]; then
    echo "Error: built MacDV binary not found." >&2
    exit 1
fi

APP_DIR="$ROOT_DIR/MacDV.app"
rm -rf "$APP_DIR"
mkdir -p "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources"

cp "$BIN_PATH" "$APP_DIR/Contents/MacOS/MacDV"
chmod +x "$APP_DIR/Contents/MacOS/MacDV"

# Generate AppIcon.icns directly via AppKit/CoreGraphics
ICON_OUT="$APP_DIR/Contents/Resources/AppIcon.icns"

generate_icns() {
    swift - "$ICON_OUT" << 'SWIFT'
import AppKit
import Foundation

let outPath = CommandLine.arguments[1]
let entries: [(String, Int)] = [
    ("icp4", 16),
    ("ic11", 32),
    ("icp5", 32),
    ("ic12", 64),
    ("ic07", 128),
    ("ic13", 256),
    ("ic08", 256),
    ("ic14", 512),
    ("ic09", 512),
    ("ic10", 1024),
]

var chunks = Data()

for (fourcc, px) in entries {
    let s = CGFloat(px)
    guard let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: px,
        pixelsHigh: px,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .deviceRGB,
        bytesPerRow: 0,
        bitsPerPixel: 0
    ) else { continue }

    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)

    // Rounded background
    let bgRect = NSRect(x: s * 0.06, y: s * 0.06, width: s * 0.88, height: s * 0.88)
    let bgPath = NSBezierPath(roundedRect: bgRect, xRadius: s * 0.18, yRadius: s * 0.18)
    NSColor(calibratedRed: 0.12, green: 0.16, blue: 0.24, alpha: 1.0).setFill()
    bgPath.fill()

    // MiniDV cassette body
    let casRect = NSRect(x: s * 0.15, y: s * 0.24, width: s * 0.70, height: s * 0.50)
    let casPath = NSBezierPath(roundedRect: casRect, xRadius: s * 0.06, yRadius: s * 0.06)
    NSColor(calibratedRed: 0.90, green: 0.92, blue: 0.95, alpha: 1.0).setFill()
    casPath.fill()

    // Top accent bar
    let barRect = NSRect(x: s * 0.15, y: s * 0.62, width: s * 0.70, height: s * 0.12)
    let barPath = NSBezierPath(roundedRect: barRect, xRadius: s * 0.03, yRadius: s * 0.03)
    NSColor(calibratedRed: 0.16, green: 0.48, blue: 0.88, alpha: 1.0).setFill()
    barPath.fill()

    // Tape window
    let winRect = NSRect(x: s * 0.24, y: s * 0.34, width: s * 0.52, height: s * 0.22)
    let winPath = NSBezierPath(roundedRect: winRect, xRadius: s * 0.04, yRadius: s * 0.04)
    NSColor(calibratedRed: 0.15, green: 0.17, blue: 0.22, alpha: 1.0).setFill()
    winPath.fill()

    // Two tape reels
    let r = s * 0.075
    for cx in [s * 0.36, s * 0.64] {
        let cy = s * 0.45
        let reel = NSBezierPath(ovalIn: NSRect(x: cx - r, y: cy - r, width: r * 2, height: r * 2))
        NSColor(calibratedRed: 0.85, green: 0.88, blue: 0.92, alpha: 1.0).setFill()
        reel.fill()
        let hub = NSBezierPath(ovalIn: NSRect(x: cx - r * 0.45, y: cy - r * 0.45, width: r * 0.9, height: r * 0.9))
        NSColor(calibratedRed: 0.15, green: 0.17, blue: 0.22, alpha: 1.0).setFill()
        hub.fill()
    }

    NSGraphicsContext.restoreGraphicsState()
    if let png = rep.representation(using: .png, properties: [:]) {
        var lenBE = UInt32(8 + png.count).bigEndian
        chunks.append(contentsOf: fourcc.utf8)
        withUnsafeBytes(of: &lenBE) { chunks.append(contentsOf: $0) }
        chunks.append(png)
    }
}

var icns = Data()
var totalBE = UInt32(8 + chunks.count).bigEndian
icns.append(contentsOf: "icns".utf8)
withUnsafeBytes(of: &totalBE) { icns.append(contentsOf: $0) }
icns.append(chunks)
try icns.write(to: URL(fileURLWithPath: outPath))
SWIFT
}

if generate_icns; then
    echo "==> Generated AppIcon.icns"
else
    echo "[build_app] Warning: icon generation failed, continuing without AppIcon.icns" >&2
fi

cat > "$APP_DIR/Contents/Info.plist" << 'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleDisplayName</key>
    <string>MacDV</string>
    <key>CFBundleExecutable</key>
    <string>MacDV</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundleIdentifier</key>
    <string>com.macdv.app</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>MacDV</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>CFBundleVersion</key>
    <string>1.0.0</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.video</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSCameraUsageDescription</key>
    <string>MacDV accesses USB MiniDV camcorders to capture DV video streams.</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSPrincipalClass</key>
    <string>NSApplication</string>
</dict>
</plist>
PLIST

echo "==> Signing MacDV.app (ad-hoc)..."
codesign --force --deep --sign - "$APP_DIR"

echo "==> Bundle ready: $APP_DIR"
du -sh "$APP_DIR"
codesign -dv --verbose=2 "$APP_DIR" 2>&1 | grep -E "Identifier|Format|Signature|TeamIdentifier" || true
otool -L "$APP_DIR/Contents/MacOS/MacDV"
