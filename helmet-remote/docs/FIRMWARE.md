# Firmware guide: helmet-remote.ino

## What it does

- Presents itself to an iPhone as a Bluetooth LE media remote called **Helmet Remote**.
- Reads the phone's music and call state through Apple's AMS and ANCS services, so the joystick can answer or decline calls.
- Drives up to three nRF24L01+ radios as a small group mesh: beacons, relaying with duplicate suppression, neighbour list, join/leave and pair packets. Audio packets are received and counted, but there is no codec or I2S in this sketch yet.
- Optional password-protected WiFi OTA updates.

## Software required

| Item | Version tested | Where |
|---|---|---|
| Arduino core for ESP32 (Espressif) | 2.0.17 (PlatformIO `espressif32@6.9.0`) | [github.com/espressif/arduino-esp32](https://github.com/espressif/arduino-esp32) |
| RF24 library (TMRh20) | 1.6.2 | [github.com/nRF24/RF24](https://github.com/nRF24/RF24) |
| Arduino IDE 2.x **or** PlatformIO | any recent | [arduino.cc](https://www.arduino.cc/en/software), [platformio.org](https://platformio.org) |

Everything else (BLE, WiFi, ArduinoOTA, mDNS, SPI) ships with the ESP32 core. No other libraries are needed, and nothing is copied into this repo.

Core 3.x is not tested. The sketch contains an ESP-IDF 5 branch for the Apple link, but the Arduino BLE API changed in core 3.x, so expect to adjust it.

## Files

| File | Purpose |
|---|---|
| `helmet-remote.ino` | The whole sketch |
| `secrets.h.example` | Template for your private `secrets.h` |
| `secrets.h` | **You create it.** Passwords. Git-ignored, never commit it |

## Build and flash (Arduino IDE)

1. Install the **esp32 by Espressif Systems** board package, version 2.0.17, in Boards Manager.
2. Install **RF24** by TMRh20 in Library Manager.
3. Copy `secrets.h.example` to `secrets.h` in the same folder and set your passwords (see below).
4. Open `helmet-remote.ino`.
5. Tools > Board: **ESP32 Dev Module**.
6. Tools > Partition Scheme: **Minimal SPIFFS (1.9MB APP with OTA)** (needed when OTA is built in).
7. Choose the port, then Upload. Open the serial monitor at **115200** baud.

## Build and flash (PlatformIO)

PlatformIO wants the sketch under `src/`. Create a project folder with this layout and copy the files in:

```
project/
  platformio.ini
  src/
    helmet-remote.ino
    secrets.h
```

`platformio.ini` (this configuration was used for the test builds):

```ini
[env:esp32dev]
platform = espressif32@6.9.0
board = esp32dev
framework = arduino
lib_deps = nrf24/RF24
board_build.partitions = min_spiffs.csv
monitor_speed = 115200
```

Then run `pio run -t upload` and `pio device monitor`.

Build results with these settings:

| Build | Flash used | RAM used |
|---|---|---|
| No `secrets.h` (OTA off) | about 1.17 MB | about 41 KB |
| With `secrets.h` (OTA on) | about 1.63 MB | about 64 KB |

The default partition leaves about 1.25 MB for the app, so the OTA build needs the **Minimal SPIFFS** layout.

## secrets.h

| Define | Needed for | Notes |
|---|---|---|
| `OTA_PASSWORD` | OTA | Password the uploader must supply |
| `OTA_AP_PASSWORD` | OTA | Password of the `Helmet-OTA` access point, at least 8 characters |
| `WIFI_STA_SSID`, `WIFI_STA_PASS` | OTA (optional) | Join your own WiFi instead of using the access point |
| `GROUP_PASSWORD` | Radio group | Devices with the same password hear each other |

OTA is only compiled in when both `OTA_PASSWORD` and `OTA_AP_PASSWORD` are defined. Without `GROUP_PASSWORD` a default is used and the boot log prints a warning.

`GROUP_PASSWORD` sets the nRF24 pipe address and group ID. It filters groups apart. It is **not encryption**: anyone with a 2.4 GHz sniffer can read the packets.

## Using OTA

1. Power on while holding the joystick PUSH, or send `o` on the serial monitor.
2. The device joins your WiFi (if `WIFI_STA_SSID` is set), or starts the `Helmet-OTA` access point at `192.168.4.1`. Join it with `OTA_AP_PASSWORD`.
3. Upload from the Arduino IDE (network port `Helmet-Remote`) or PlatformIO with `--upload-port <ip>` and `--auth=<OTA_PASSWORD>`. The port is 3232.
4. OTA switches itself off after 2 minutes unless an update is running. WiFi stays off the rest of the time.

## Joystick controls (phone connected)

| Input | Action |
|---|---|
| Up | Next song |
| Down | Play / pause toggle |
| Down twice (within 450 ms) | Play the current song from the start |
| Left | Answer incoming call |
| Right | Decline incoming call |
| Push | Ignore incoming call (silences the ringing LED pattern) |
| Push held 2.5 s (no call ringing) | Open the pairing window for 60 s |

A single Down is acted on only after 450 ms, so a double flick can be told apart. Change `DOUBLE_MS` to tune this.

## Pairing a phone

1. A new phone can pair only while the **pairing window** is open. It opens at power-on if the device has no saved pairings. Otherwise hold PUSH for 2.5 s or send `p`.
2. On the iPhone open Settings > Bluetooth and choose **Helmet Remote**.
3. The window closes after 60 s or as soon as a phone pairs. Already paired phones reconnect without it.
4. Send `x` on the serial monitor to erase all saved pairings.

## Serial monitor commands (115200 baud)

| Key | Action |
|---|---|
| `r` | Radio diagnostics |
| `s` | nRF module status (`nrf1 active` and so on) |
| `1` / `2` / `3` | Send a test ping on radio 1 / 2 / 3 |
| `b` | Send a beacon |
| `n` | List mesh neighbours |
| `g` / `l` | Announce group join / leave |
| `k` | Send a pair request |
| `p` | Open the pairing window |
| `o` | Start OTA (if built in) |
| `x` | Clear BLE pairings |
| `j` | Print one joystick reading |
| `c` | Re-calibrate the joystick centre |
| `d` | Toggle continuous joystick output |

## Radio design

- **Channels** are 2400 + channel MHz. The licence-free band ends at 2483.5 MHz, so every channel must be 83 or lower. The build fails if one is higher. Group channel is 80, monitor radios use 78 and 82, the loopback test uses 74.
- **Roles.** With two or more radios, the first is receive-only and the second transmit-only, both on the group channel. A third radio stays on its own channel as a monitor. With one radio, it switches between receive and transmit.
- **Packet** (32 bytes): 10-byte header (magic, type, TTL, slot, group ID, source node ID, 16-bit sequence number) and a 22-byte payload.
- **Relay.** A packet with TTL above 1 is re-sent after a random 2–8 ms delay. Duplicates are dropped using the last 16 (node, sequence) pairs.
- **Control packets** (join, leave, pair) are sent three times, since hardware auto-ack cannot work with many receivers answering at once. A pair request is answered with a pair acknowledgement while the pairing window is open.
- **Power level** is low (`RF24_PA_LOW`) and data rate is 2 Mbps with a 16-bit CRC.

## Known limits

- No encryption or authentication of radio packets.
- No audio codec or I2S path. `onAudioFrame()` only counts frames.
- Not yet tested on hardware: the pairing window, OTA on demand, the RX/TX radio split and relaying. Bench-test these first.
- With both radios on the same channel a few centimetres apart, the receiver may be desensitised by the transmitter. The log line "Heard our own ping" confirms the receiver hears at all. If reception is weak, increase the spacing between modules.
- The hardware tuning ideas (codec choice, latency targets, power measurements) are in `../../docs/LATENCY_RANGE_TEST_PLAN.md`.

## Boot breadcrumbs

If the ESP32 resets abnormally (panic, watchdog, brownout), the next boot prints the reset reason and the stage it died in, for example `Previous run died during stage: BLE HID`. A brownout reset points to the power supply, see `CONNECTIONS.md`.
