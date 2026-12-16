# MacDV

**MacDV** is a lightweight native macOS (Apple Silicon) MiniDV capture utility and batch MP4 converter—a native macOS equivalent to **WinDV** with zero third-party dependencies.

## What It Is For

Standard macOS frameworks such as `AVFoundation` cannot ingest raw DV streams delivered by MiniDV camcorders over USB (`UVC VS_FORMAT_DV`). MacDV solves two tasks using only built-in macOS frameworks (`IOKit`, `VideoToolbox`, `AVFoundation`, `CoreImage`, `AudioToolbox`, `AppKit`):

1. **Direct USB MiniDV Capture → OpenDML AVI**  
   Captures raw PAL/NTSC DV streams directly from USB via userspace `IOKit`, unshuffles IEC 61834 audio (48 kHz 16-bit and 32 kHz 12-bit), writes **Type-2** (or Type-1) **OpenDML AVI** files without 2/4 GB size limits, and automatically splits clips on tape recording-date/time discontinuities (`<prefix>.<yy>-<mm>-<dd>_<hh>-<mm>.<ss>.avi`).
2. **Smart Batch Conversion → MP4**  
   Converts captured `.avi` and `.dv` files (including nested folder trees) into modern `.mp4` (`faststart`) using Apple Silicon's hardware media engine and Metal/CoreImage GPU processing—handling deinterlacing (Bob 50p/59.94p, Standard 25p/29.97p, or Off), square-pixel aspect scaling (`4:3` / `16:9`), and HEVC / H.264 encoding.

---

## Requirements

- **Platform:** Apple Silicon (`arm64`), macOS 13+
- **Dependencies:** None (macOS system frameworks only)

## Installation (Releases)

1. Download `MacDV-<version>-arm64.dmg` from **Releases**.
2. Open the `.dmg` and drag `MacDV.app` into **Applications**.
3. Because release builds are ad-hoc signed, macOS Gatekeeper may block the first launch; right-click `MacDV.app` → **Open**, or run:
   ```bash
   xattr -cr /Applications/MacDV.app
   ```

## Build from Source

Build the `.app` bundle or package a release `.dmg` (`dist/MacDV-<version>-arm64.dmg` + `.sha256`):

```bash
./build_app.sh      # creates MacDV.app
./build_dmg.sh      # builds MacDV.app and packages dist/MacDV-<version>-arm64.dmg
```

Or build the CLI and run tests directly:

```bash
swift build -c release
swift test
```

---

## How to Use

### 1. GUI (`MacDV.app`)

#### Capture Tab (USB → AVI)
1. Switch your MiniDV camcorder to **VCR / Play** mode and connect it via USB.
2. Click **Refresh** and select the camcorder from the device dropdown.
3. Choose an output folder and filename prefix (e.g. `tape`).
4. *(Optional)* Click **Config...** to adjust:
   - **Discontinuity threshold (sec):** splits into a new AVI whenever tape `RecDate/RecTime` jumps by more than this value (`0` disables splitting).
   - **Max AVI frames:** maximum frames per AVI file (`0` = unlimited OpenDML).
   - **AVI Type:** **Type-2** (`vids`/`dvsd` + `auds`/PCM, recommended for NLEs and players) or **Type-1** (`ivas`).
5. Toggle **Preview** on/off as needed, start tape playback, and click **Capture** (click **Stop** when done).

#### Converter (MP4) Tab (AVI / DV → MP4)
1. Click **Add Files...** or **Add Folder...** (or drag and drop files/folders onto the queue). Enable **Include subfolders (Recursive)** to scan nested directories.
2. Choose where `.mp4` outputs are saved:
   - **Next to originals** — places `.mp4` files alongside each source file;
   - **Mirror folder tree** — mirrors the relative subfolder structure into your chosen folder.
3. Pick a **Preset** (e.g. `Auto (Smart Recommended)`, `Apple Ecosystem (HEVC 50p/60p)`, `Universal Compatibility (H.264)`, `High Bitrate Master`) or customize **Deinterlace**, **Codec**, **Aspect**, **Bitrate**, **Audio**, and **On Exists** policy. You can save custom presets with **+ Save**.
4. Click **Start** to batch-convert the queue (**Pause** / **Cancel** and **Reveal in Finder** are available at any time).

---

### 2. CLI (`macdv-cli`)

Built binary path: `.build/release/macdv-cli` (run `--help` for full options).

- **Inspect USB devices & descriptors:**
  ```bash
  .build/release/macdv-cli --list
  .build/release/macdv-cli --inspect --raw
  ```
- **Capture USB stream to OpenDML AVI with scene splitting:**
  ```bash
  .build/release/macdv-cli --avi ~/Movies/MacDV --prefix tape --discontinuity 1
  ```
- **Batch-convert a folder tree to MP4:**
  ```bash
  .build/release/macdv-cli --convert ~/Movies/MacDV --recursive --preset "Auto (Smart Recommended)"
  ```
- **List available presets or run built-in core self-tests:**
  ```bash
  .build/release/macdv-cli --list-presets
  .build/release/macdv-cli --selftest
  ```

---

## Troubleshooting

- **`kIOReturnExclusiveAccess` when opening the USB interface:**  
  macOS camera daemons (`UVCAssistant` / `VDCAssistant`) sometimes claim the UVC interface automatically. MacDV attempts `USBInterfaceOpenSeize` first; if access is still blocked, close apps using the camera and release the daemon:
  ```bash
  sudo killall VDCAssistant AppleCameraAssistant UVCAssistant
  ```
