# Connections: ESP32 Helmet Remote

All pin numbers are **GPIO numbers** on the ESP32 DevKit V1. They match the pin definitions in `helmet-remote.ino`.

## Joystick

| Joystick pin | ESP32 pin | Notes |
|---|---|---|
| +5V / VCC | **3V3** | Power it from 3.3 V. GPIO34 and GPIO35 tolerate at most about 3.6 V |
| GND | GND | |
| VRx | GPIO34 | ADC1, input-only, no internal pull resistor |
| VRy | GPIO35 | ADC1, input-only, no internal pull resistor |
| SW | GPIO25 | Push switch, active low, uses the internal pull-up |

Leave the stick centred while powering on. The firmware measures the resting centre at boot. If the stick is mounted rotated or mirrored, change `JOY_SWAP_XY`, `JOY_INVERT_X` and `JOY_INVERT_Y` in the sketch.

## nRF24L01+ modules

All modules share one SPI bus (VSPI with remapped pins) and each has its own CE and CSN.

| nRF24 pin | ESP32 pin | Notes |
|---|---|---|
| GND | GND | Common ground for all modules |
| VCC | 3V3 | **3.3 V only.** Needs a stable supply, see "Power" below |
| SCK | GPIO18 | Shared |
| MISO | GPIO19 | Shared. The firmware enables the internal pull-up so an empty slot reads 0xFF |
| MOSI | GPIO13 | Shared |
| IRQ | not connected | Not used |

| Radio | CE | CSN |
|---|---|---|
| nRF1 | GPIO4 | GPIO5 |
| nRF2 | GPIO33 | GPIO32 |
| nRF3 (optional) | GPIO26 | GPIO27 |

Typical nRF24 module header (check the silkscreen on your module, orientations differ):

```
GND  VCC
CE   CSN
SCK  MOSI
MISO IRQ
```

## Wiring overview

```
                      ESP32 DevKit V1
                 +---------------------------+
 Joystick        |                           |        nRF24L01+ (x2 or x3)
 VRx  ---------->| GPIO34              GPIO18|-------> SCK   (all modules)
 VRy  ---------->| GPIO35              GPIO19|<------- MISO  (all modules)
 SW   ---------->| GPIO25              GPIO13|-------> MOSI  (all modules)
 VCC  <----------| 3V3                    3V3|-------> VCC   (all modules)
 GND  ---------- | GND                    GND|-------- GND   (all modules)
                 |                     GPIO4 |-------> CE    nRF1
                 |                     GPIO5 |-------> CSN   nRF1
                 |                    GPIO33 |-------> CE    nRF2
                 |                    GPIO32 |-------> CSN   nRF2
                 |                    GPIO26 |-------> CE    nRF3 (optional)
                 |                    GPIO27 |-------> CSN   nRF3 (optional)
                 |      GPIO2 = onboard LED  |
                 +---------------------------+
```

## Power

The nRF24L01+ draws short current bursts. A weak or noisy 3.3 V rail makes modules disappear after boot or reset the ESP32 (brownout).

- Put a **10 µF + 100 nF** capacitor pair across VCC and GND **right at each nRF24 module**.
- Put a **470–1000 µF** electrolytic across the ESP32's 3V3/5V input rail. Mind the polarity.
- Keep all grounds common and the SPI wires short.
- If a module still drops out, power it from an adapter board with its own 3.3 V regulator (see `PARTS_LIST.md`).

## Pins to be careful with

| Pin | Why |
|---|---|
| GPIO5 (nRF1 CSN) | A boot strapping pin. Idle high is fine, do not hold it low at power-on |
| GPIO2 | Onboard LED and a strapping pin. Do not connect anything else to it |
| GPIO34, GPIO35 | Input-only. They cannot drive anything and have no pull resistors |
| GPIO12 | Not used. It is a strapping pin that selects flash voltage, so avoid pulling it high at boot |

## Onboard LED (GPIO2) patterns

| Pattern | Meaning |
|---|---|
| Fast blink (125 ms) | Pairing window is open |
| Medium blink (300 ms) | Incoming call ringing (silenced by PUSH) |
| Short flash once a second | OTA is running |
| Slow blink (1 s) | Phone connected |
| Solid on | Advertising, waiting for a phone |

## Bring-up checks

1. Power on with the USB cable and open the serial monitor at 115200 baud.
2. The joystick line should show a centre near 2000 with low noise. If it says "NOT DETECTED", check VCC, GND and the VRx/VRy wires.
3. Each fitted radio should print `chip present` and later `nrfN active`. Send `s` to see the status again.
4. With two radios, the boot log prints a loopback test. `PASS` means one module transmitted and the other received.
