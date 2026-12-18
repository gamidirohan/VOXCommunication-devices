# Parts list: ESP32 Helmet Remote

Everything needed to build the prototype that `helmet-remote.ino` runs on. The list comes from the pin definitions and comments in the code.

Purchase links are **search links**, not product pages. Amazon.in and Robu.in could not be checked from the build environment, so no exact product URL is claimed. Use the "What to look for" column to pick the right listing, and check the seller's photos against it.

## Required

| Qty | Part | What to look for | Why | Amazon.in | Robu.in |
|---|---|---|---|---|---|
| 1 | ESP32 DevKit V1 | 30-pin board with an **ESP-WROOM-32** module (original ESP32, not S2/S3/C3), CP2102 or CH340 USB chip, EN and BOOT buttons | Runs the firmware, BLE and WiFi | [search](https://www.amazon.in/s?k=ESP32+DevKit+V1+30+pin+ESP-WROOM-32) | [search](https://robu.in/?s=ESP32+DevKit+V1&post_type=product) |
| 2 (3 optional) | nRF24L01+ module | Standard 8-pin module with the PCB trace antenna. Avoid the "PA+LNA" version with the SMA antenna (see notes) | Intercom radio link. The code expects two, a third is optional | [search](https://www.amazon.in/s?k=nRF24L01%2B+2.4GHz+wireless+transceiver+module) | [search](https://robu.in/?s=nRF24L01%2B&post_type=product) |
| 1 | Analog joystick module | KY-023 / PS2 style: 5 pins (GND, +5V, VRx, VRy, SW), two 10 kΩ potentiometers and a push switch | Media and call control | [search](https://www.amazon.in/s?k=KY-023+analog+joystick+module+arduino) | [search](https://robu.in/?s=analog+joystick+module&post_type=product) |
| 1 | Electrolytic capacitor 470–1000 µF, 10 V or higher | Through-hole, observe polarity | Smooths the 3.3 V rail against radio current spikes | [search](https://www.amazon.in/s?k=1000uF+16V+electrolytic+capacitor) | [search](https://robu.in/?s=1000uF+16V+capacitor&post_type=product) |
| 3 | Electrolytic or tantalum capacitor 10 µF | One per nRF24 module (use 3 even if only 2 are fitted) | Local decoupling at each radio | [search](https://www.amazon.in/s?k=10uF+25V+electrolytic+capacitor) | [search](https://robu.in/?s=10uF+25V+capacitor&post_type=product) |
| 3 | Ceramic capacitor 100 nF (0.1 µF) | Any ceramic, 16 V or higher | Local decoupling at each radio | [search](https://www.amazon.in/s?k=100nF+ceramic+capacitor+0.1uF) | [search](https://robu.in/?s=100nF+ceramic+capacitor&post_type=product) |
| 1 | Breadboard or perfboard | Half-size breadboard is enough for testing; perfboard for a fixed build | Mounting and wiring | [search](https://www.amazon.in/s?k=half+size+breadboard+400+points) | [search](https://robu.in/?s=breadboard&post_type=product) |
| 1 set | Jumper wires | Male-to-male for breadboard, female-to-female or male-to-female for the nRF24 header. Keep them short, the SPI bus runs at 4 MHz | Wiring | [search](https://www.amazon.in/s?k=dupont+jumper+wires+male+female+set) | [search](https://robu.in/?s=jumper+wires&post_type=product) |
| 1 | USB data cable | Must match the board (micro-USB or USB-C) and carry data, not charge only | Flashing and serial monitor | [search](https://www.amazon.in/s?k=micro+usb+data+cable) | [search](https://robu.in/?s=micro+usb+cable&post_type=product) |

## Optional

| Qty | Part | Why | Amazon.in | Robu.in |
|---|---|---|---|---|
| 2–3 | nRF24L01 socket adapter with 3.3 V regulator (5 V input) | More stable radio supply than jumper wires from the DevKit | [search](https://www.amazon.in/s?k=nRF24L01+adapter+board+3.3V+regulator) | [search](https://robu.in/?s=nRF24L01+adapter&post_type=product) |
| 1 | USB power meter | Measuring current in each mode (see `docs/LATENCY_RANGE_TEST_PLAN.md`) | [search](https://www.amazon.in/s?k=USB+power+meter+voltage+current+tester) | [search](https://robu.in/?s=USB+power+meter&post_type=product) |
| 1 | Multimeter | Checking the 3.3 V rail and continuity | [search](https://www.amazon.in/s?k=digital+multimeter) | [search](https://robu.in/?s=digital+multimeter&post_type=product) |
| 1 | Battery power for use on a helmet | **Not specified by the code and not tested.** The DevKit takes 5 V on VIN/USB. A protected Li-ion cell with a 5 V boost converter, or a small power bank, are the usual options. Choose a unit with over-discharge and short-circuit protection | [search](https://www.amazon.in/s?k=18650+battery+protection+charging+boost+module) | [search](https://robu.in/?s=18650+boost+module&post_type=product) |

## Notes on choosing parts

- **DevKit variants.** Boards sold as "ESP32 DevKit V1" differ in USB chip and in whether the second row of pins is labelled the same way. The GPIO numbers in `CONNECTIONS.md` are GPIO numbers, not board labels (D4, D5 and so on). Check them against the silkscreen of your board.
- **Standard nRF24L01+ rather than PA+LNA.** The amplified modules draw much more current on transmit, which the DevKit's onboard regulator is not sized for. They can also radiate above the EU licence-free limit. The firmware is set to low transmit power for a standard module.
- **Counterfeit nRF24 chips are common.** Many cheap modules use clones (for example the Si24R1 or BK2423). The firmware's presence probe usually still accepts them. If the boot log says a slot is "not found" with correct wiring, try another module before debugging further.
- **Joystick supply.** Power the joystick from 3.3 V, not 5 V. GPIO34 and GPIO35 tolerate at most about 3.6 V.
- **Capacitor sizes** come from the hardware note in the firmware source. They are minimums, not a tested optimum.

## Not in this list

The Easy Tour V1 retail hardware (display, codec, amplifiers, battery) is not documented in this repo. See `docs/BOM_TEMPLATE.md` for a template to fill in from its real schematic.
