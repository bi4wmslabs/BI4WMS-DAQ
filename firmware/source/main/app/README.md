# Firmware App Split

This directory keeps the ESP32-specific firmware implementation split into focused units while preserving a single translation unit build in `main.cpp`.

- `oasis_usb.ipp`: TinyUSB descriptors, CDC callbacks, serial I/O helpers
- `oasis_config.ipp`: NVS-backed device info and stored sampling parameters
- `oasis_storage_core.ipp`: storage ownership, firmware update, SD hotplug helpers
- `oasis_ui.ipp`: LEDs, buzzer, ready/identify animations
- `oasis_sampling_core.ipp`: ADC, PWM, one-wire framing, low-level sampling helpers
- `oasis_storage_sd.ipp`: SD-card mounting and measurement file metadata output
- `oasis_sampling_runtime.ipp`: ISR path, live stream, sampling flows
- `oasis_wifi.ipp`: Wi-Fi AP lifecycle and related preferences
- `oasis_network_runtime.ipp`: TCP server and sync preamble detection
