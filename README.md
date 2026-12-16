# MacDV

Нативный аналог WinDV для macOS (Apple Silicon, arm64) для оцифровки MiniDV-видеопотока по USB напрямую через IOKit (UVC `VS_FORMAT_DV`).

## Сборка

### GUI-приложение `MacDV.app`

```bash
./build_app.sh
open MacDV.app
```

В окне **Config...** доступны настройки в стиле WinDV:
- **Discontinuity threshold (sec)** — порог разрыва `RecDate`/`RecTime` в секундах для автоматической разбивки по сценам (`0` — писать одним файлом).
- **Max AVI size (frames)** — максимальное число кадров в одном файле (`0` — без лимита, поддержка OpenDML 1.02 > 4 ГБ).
- **AVI Format** — `Type-2` (`vids` + `auds` PCM, по умолчанию) или `Type-1` (`ivas`).
- **Video FourCC** — `dvsd` (Premiere Pro / DaVinci Resolve / VLC) или `dvcp / dvc ` (совместимость с QuickTime Player).

### Сборка CLI и тестов

```bash
swift build -c release
swift test
```

## Использование `macdv-cli`

```bash
# Список USB-устройств с отметкой UVC VideoStreaming / DV
.build/release/macdv-cli --list

# Подробный дамп дескрипторов и владельцев интерфейсов (и --raw для hex config descriptor)
.build/release/macdv-cli --inspect --raw

# Проверка UVC Probe/Commit и выбора Alternate Setting без запуска захвата
.build/release/macdv-cli --probe

# Захват сырого DV-потока (.dv)
.build/release/macdv-cli --dump ~/Desktop/test.dv --seconds 20 --verbose

# Автономный self-test без камеры (UVC-парсер, сборщик кадров, SPSC ring buffer)
.build/release/macdv-cli --selftest

# Пакетная конвертация AVI/DV в MP4 (с автоподбором, пресетами и рекурсией)
.build/release/macdv-cli --list-presets
.build/release/macdv-cli --convert ~/Desktop/macdv_test --recursive --out ~/Desktop/macdv_mp4 --preset "Auto (Smart Recommended)"
```

## Диагностика `kIOReturnExclusiveAccess` (0xE00002C5)

Если интерфейс занят системным драйвером/демоном камеры (`VDCAssistant`, `AppleCameraAssistant`, `UVCAssistant` или приложением):

1. Закройте все приложения, которые могут обращаться к камере: FaceTime, Photo Booth, QuickTime Player, Zoom, Teams, Telegram, браузеры с вкладками видеозвонков.
2. Проверьте текущего владельца интерфейса:
   ```bash
   ioreg -p IOService -l -w0 -r -c IOUSBHostInterface | grep -E "bInterfaceClass|bInterfaceSubClass|bInterfaceNumber|UsbExclusiveOwner|IOUserClientCreator"
   .build/release/macdv-cli --inspect
   ```
3. Перезапустите системные демоны камеры и сразу повторите захват:
   ```bash
   sudo killall VDCAssistant AppleCameraAssistant UVCAssistant 2>/dev/null
   .build/release/macdv-cli --dump ~/Desktop/test.dv --seconds 20 --verbose
   ```
4. При необходимости запустите утилиту с `sudo` (`USBInterfaceOpenSeize` включён по умолчанию; отключить можно флагом `--no-seize`).
5. Переподключите USB-кабель или переключите режим на камере и обратно, затем повторите.
