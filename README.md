# MacDV

Нативный аналог WinDV для macOS (Apple Silicon, arm64) для оцифровки MiniDV-видеопотока по USB напрямую через IOKit (UVC `VS_FORMAT_DV`).

## Сборка (Этап 1)

```bash
./scripts/spm.sh build -c release
```

## Известная проблема CLT

Если в `/Library/Developer/CommandLineTools` остались устаревшие `.private.swiftinterface` от старых версий CLT (`Apple Swift version 5.10`), `swift build` может падать на линковке манифеста `Package.swift`. Обёртка [`scripts/spm.sh`](scripts/spm.sh) автоматически обходит это через временный overlay `SWIFTPM_CUSTOM_LIBS_DIR`. Постоянное исправление (по желанию):

```bash
sudo rm /Library/Developer/CommandLineTools/usr/lib/swift/pm/ManifestAPI/PackageDescription.swiftmodule/*.private.swiftinterface
# или полная переустановка CLT (рекомендуется перед Этапом 3):
sudo rm -rf /Library/Developer/CommandLineTools && xcode-select --install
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
