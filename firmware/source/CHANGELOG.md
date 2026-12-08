# Changelog

All notable changes to OASIS firmware are documented here.

This project follows the firmware version from `PROJECT_VER` in `CMakeLists.txt`.
Major versions should stay aligned with the matching `oasis-api`, `oasis-tui`,
and `oasis-gui` release lines.

## Unreleased

### Added

- Standalone ESP-IDF firmware repository layout.
- GitLab CI pipeline for ERIS and UROS firmware builds, packaging, and tagged
  releases.

## 4.0.0-b5 - 2026-05-12

### Added

- ESP-IDF v6 firmware for ESP32-S3 boards.
- ERIS and UROS hardware variant selection at build time.
- USB CDC serial command interface.
- USB MSC mass-storage exposure for SD-card-backed acquisition file retrieval.
- `firmware.bin` drag-and-drop update flow for boards already running OASIS
  firmware.
- Factory-flash artifact generation for first flash or recovery workflows.
- SCPI command interface over USB CDC serial.
- Acquisition-oriented SCPI subset over TCP port `5025`.
- exFAT SD-card storage support.

### Changed

- Current firmware architecture moved from legacy Arduino firmware to ESP-IDF.
- Stored acquisition files are retrieved from the USB MSC volume instead of CDC
  serial payload transfer.
- SCPI is the primary command interface; legacy `OASIS.*` commands remain
  compatibility commands.
