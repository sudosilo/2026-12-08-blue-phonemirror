# Changelog

2026-12-12, v2026.12.12b. Wall layout now reaches every board, and FIND BOARDS lists every board on the WiFi even when older boards share the same id.

2026-12-12, v2026.12.12. The flasher now reads back each board ID, and board setup lives in the flasher. Added a photo book and an SD card wall mode with a sync wire, plus an SD card packer page. Boards can show doors and little houses demos with shared rain, a WiFi clock sync, and demo settings in board setup. The Android app now uses the USB bridge so boards show up in the flasher list.

2026-12-08, v2026.12.08. Created Phone Mirror with ESP32 board firmware, an Android app, and a web flasher. Mirroring now runs over the USB cable first with WiFi as the fallback, and an unflashed board is detected. The app flashes the board itself, sets up its WiFi over the cable, and finds it on home WiFi. A screens menu adds board ids, a wall mode with synced flips, and a same picture on every board mode. Landscape follows the phone.
