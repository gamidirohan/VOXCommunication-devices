# ESP32 Helmet Remote

Prototype helmet remote and radio intercom skeleton on an ESP32 DevKit V1: a joystick that controls an iPhone's music and calls over Bluetooth LE, plus up to three nRF24L01+ radios forming a small group mesh.

Status: builds with Arduino core 2.0.17 and RF24 1.6.2. Not yet tested on hardware.

## Contents

| File | What it is |
|---|---|
| [`helmet-remote.ino`](helmet-remote.ino) | The firmware |
| [`secrets.h.example`](secrets.h.example) | Template for the private `secrets.h` (passwords) |
| [`docs/PARTS_LIST.md`](docs/PARTS_LIST.md) | What to buy, with Amazon.in and Robu.in search links |
| [`docs/CONNECTIONS.md`](docs/CONNECTIONS.md) | Pin-by-pin wiring, power notes, LED patterns, bring-up checks |
| [`docs/FIRMWARE.md`](docs/FIRMWARE.md) | Build, flash, OTA, pairing, controls, serial commands, radio design, limits |
| [`../docs/BOM_TEMPLATE.md`](../docs/BOM_TEMPLATE.md) | Bill of materials template for the Easy Tour V1 retail hardware |
| [`../docs/LATENCY_RANGE_TEST_PLAN.md`](../docs/LATENCY_RANGE_TEST_PLAN.md) | Latency, range and power test plan |

## Quick start

1. Buy the parts in `docs/PARTS_LIST.md` and wire them as in `docs/CONNECTIONS.md`.
2. Install the ESP32 core 2.0.17 and the RF24 library.
3. Copy `secrets.h.example` to `secrets.h` and set your own passwords.
4. Select **ESP32 Dev Module** with the **Minimal SPIFFS (1.9MB APP with OTA)** partition scheme, then upload `helmet-remote.ino`.
5. Open the serial monitor at 115200 baud and follow `docs/FIRMWARE.md`.

## Licence and third-party code

No licence has been chosen for this sketch. Add one before redistributing it. The main repository's copyright notice covers the VOX firmware, not this sketch. The sketch uses [arduino-esp32](https://github.com/espressif/arduino-esp32) and [RF24](https://github.com/nRF24/RF24), which keep their own licences and are not copied into this repo.
