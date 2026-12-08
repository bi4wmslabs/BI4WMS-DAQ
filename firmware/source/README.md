# OASIS Firmware

Current OASIS firmware for the v4 release line. This project builds with ESP-IDF and targets the ESP32-S3.

## Version and Runtime

- Firmware major release line: `4`
- ESP-IDF: `v6.0.0`
- Target: `esp32s3`
- USB serial baudrate: `1000000`
- SD card format: `exFAT`
- USB device mode: CDC serial plus MSC mass storage

Keep firmware, `oasis-api`, `oasis-tui`, and `oasis-gui` major versions aligned.

## Storage and Updates

- Stored acquisitions are written to the exFAT SD card as `.OASISraw` and `.OASISmeta` files.
- Stored acquisition files are retrieved from the USB MSC volume, not transferred over CDC serial.
- Boards already running OASIS firmware update from a release `firmware.bin` copied to the root of the MSC volume. After the host ejects/unmounts the volume, the board applies the update and reboots automatically.
- First flash or recovery of a blank board uses the full flash bundle and factory flasher. Do not use `firmware.bin` alone for first flash.

## Build

```bash
source /Users/jmaierhofer/esp/esp-idf-v6.0-release/export.sh
idf.py set-target esp32s3
idf.py build
```

## Flash

```bash
source /Users/jmaierhofer/esp/esp-idf-v6.0-release/export.sh
idf.py -p <PORT> flash monitor
```

## Documentation

- Command reference: `docs/COMMANDS.md`
- Factory flashing utility: `../oasis-factoryflasher/`
