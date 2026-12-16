#!/usr/bin/env bash
set -euo pipefail

CLT="$(xcode-select -p)"
PM_DIR="$CLT/usr/lib/swift/pm"
PD_DIR="$PM_DIR/ManifestAPI/PackageDescription.swiftmodule"
PRIV_IFACE="$PD_DIR/arm64-apple-macos.private.swiftinterface"

if [[ -f "$PRIV_IFACE" ]] && grep -q "swift-compiler-version: Apple Swift version 5\." "$PRIV_IFACE"; then
    OVERLAY="${TMPDIR:-/tmp}/macdv-pmlibs"
    rm -rf "$OVERLAY"
    mkdir -p "$OVERLAY/ManifestAPI/PackageDescription.swiftmodule"
    ln -s "$PM_DIR/ManifestAPI/libPackageDescription.dylib" "$OVERLAY/ManifestAPI/libPackageDescription.dylib"
    ln -s "$PM_DIR/ManifestAPI/CompilerPluginSupport.swiftmodule" "$OVERLAY/ManifestAPI/CompilerPluginSupport.swiftmodule"
    ln -s "$PD_DIR/arm64-apple-macos.swiftinterface" "$OVERLAY/ManifestAPI/PackageDescription.swiftmodule/arm64-apple-macos.swiftinterface"
    ln -s "$PD_DIR/arm64-apple-macos.swiftdoc" "$OVERLAY/ManifestAPI/PackageDescription.swiftmodule/arm64-apple-macos.swiftdoc"
    ln -s "$PM_DIR/PluginAPI" "$OVERLAY/PluginAPI"
    export SWIFTPM_CUSTOM_LIBS_DIR="$OVERLAY"
    echo "[spm.sh] Warning: stale CLT file detected ($PRIV_IFACE); using SWIFTPM_CUSTOM_LIBS_DIR overlay." >&2
    echo "[spm.sh] Permanent fix: sudo rm \"$PD_DIR\"/*.private.swiftinterface (or reinstall CLT: sudo rm -rf /Library/Developer/CommandLineTools && xcode-select --install)." >&2
fi

exec swift "$@"
