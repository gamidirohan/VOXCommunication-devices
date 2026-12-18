# Easy Tour V1: Bill of Materials (template)

Fill in each row from the real schematic. The "Likely part" column is a guess from the README and is **not confirmed**. Replace or delete every guess.

Hardware revision: TBD
Date: TBD

| Ref | Block | Function | Likely part (unconfirmed) | Actual MPN | Qty | Supplier | Unit cost | Notes |
|---|---|---|---|---|---|---|---|---|
| U1 | MCU / radio | BT Classic + 2.4 GHz mesh | ESP32-family module | TBD | 1 | TBD | TBD | Needs A2DP, so must support BT Classic |
| U2 | Audio codec | Stereo ADC/DAC, mic input | TBD | TBD | 1 | TBD | TBD | |
| U3, U4 | Amplifiers | Left and right ("VOX DUALAMP") | Class-D preferred | TBD | 2 | TBD | TBD | |
| MK1 (MK2) | Microphone | Voice capture | MEMS or electret | TBD | 1-2 | TBD | TBD | 2 mics needed for noise cancelling |
| DS1 | Display | Mode and group info | Small OLED/LCD | TBD | 1 | TBD | TBD | |
| SW | Controls | Mode and call control | Buttons / encoder | TBD | TBD | TBD | TBD | |
| BT1 | Battery | Power | Li-ion/LiPo cell | TBD | 1 | TBD | TBD | Capacity: TBD mAh |
| U5 | Charger IC | Li-ion charging | TBD | TBD | 1 | TBD | TBD | |
| U6 | Regulator | Main rail | Buck preferred over LDO | TBD | 1 | TBD | TBD | |
| U7 | Fuel gauge | Battery level | TBD | TBD | 0-1 | TBD | TBD | |
| J1 | USB-C | Charging and flashing | TBD | TBD | 1 | TBD | TBD | Waterproofing: TBD |
| ANT1 | Antenna | RF | PCB / chip / external | TBD | 1 | TBD | TBD | Keep clear of head and battery |
| PAD | Variant A contacts | Helmet mic/speaker pads | TBD | TBD | TBD | TBD | TBD | |
| J2 | 3.5 mm jacks | Variant B | TBD | TBD | 2 | TBD | TBD | |
| ENC | Enclosure and mount | Housing, helmet mount | TBD | TBD | 1 | TBD | TBD | IP rating: TBD |

## Items to confirm exist in the design

- [ ] Battery protection (over-current, over-temperature, short-circuit)
- [ ] ESD protection on USB and exposed pads
- [ ] Wind-noise protection on the microphone (mesh or port design)
- [ ] Ingress protection rating and vibration/temperature limits
- [ ] Dedicated mic path for siren detect (feature under development)
- [ ] Flash partitioning and bootloader that support over-the-air updates
- [ ] Test points for current measurement per rail

## Totals

Prototype unit cost: TBD (sell price is 80 EUR excluding shipping)
