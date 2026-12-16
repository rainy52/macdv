#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

SKIP_BUILD=0
VERSION=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-build)
            SKIP_BUILD=1
            shift
            ;;
        --version)
            if [[ $# -lt 2 ]]; then
                echo "Error: --version requires an argument." >&2
                exit 2
            fi
            VERSION="$2"
            shift 2
            ;;
        -h|--help)
            echo "Usage: $0 [--skip-build] [--version X.Y.Z]"
            exit 0
            ;;
        *)
            echo "Error: unknown option: $1" >&2
            exit 2
            ;;
    esac
done

if [[ "$SKIP_BUILD" -eq 0 ]]; then
    "$ROOT_DIR/build_app.sh"
fi

APP_DIR="$ROOT_DIR/MacDV.app"
if [[ ! -d "$APP_DIR" ]]; then
    echo "Error: $APP_DIR not found. Run ./build_app.sh first or omit --skip-build." >&2
    exit 1
fi

echo "==> Verifying code signature of MacDV.app..."
codesign --verify --deep --strict "$APP_DIR"

if [[ -z "$VERSION" ]]; then
    PLIST_PATH="$APP_DIR/Contents/Info.plist"
    if [[ -f "$PLIST_PATH" ]] && command -v /usr/libexec/PlistBuddy >/dev/null 2>&1; then
        VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$PLIST_PATH" 2>/dev/null || true)"
    fi
    if [[ -z "$VERSION" ]]; then
        VERSION="1.0.0"
    fi
fi

STAGING_DIR="$(mktemp -d "${TMPDIR:-/tmp}/macdv-dmg.XXXXXX")"
trap 'rm -rf "$STAGING_DIR"' EXIT

echo "==> Staging MacDV.app and Applications link..."
ditto "$APP_DIR" "$STAGING_DIR/MacDV.app"
ln -s /Applications "$STAGING_DIR/Applications"

DIST_DIR="$ROOT_DIR/dist"
mkdir -p "$DIST_DIR"

DMG_NAME="MacDV-${VERSION}-arm64.dmg"
DMG_PATH="$DIST_DIR/$DMG_NAME"
rm -f "$DMG_PATH" "${DMG_PATH}.sha256"

echo "==> Creating compressed DMG ($DMG_NAME)..."
hdiutil create \
    -volname "MacDV" \
    -srcfolder "$STAGING_DIR" \
    -ov \
    -format UDZO \
    -imagekey zlib-level=9 \
    "$DMG_PATH"

echo "==> Verifying DMG..."
hdiutil verify "$DMG_PATH"

echo "==> Generating SHA-256 checksum..."
(cd "$DIST_DIR" && shasum -a 256 "$DMG_NAME" > "${DMG_NAME}.sha256")

echo "==> Release DMG ready: $DMG_PATH"
du -sh "$DMG_PATH"
cat "${DMG_PATH}.sha256"
