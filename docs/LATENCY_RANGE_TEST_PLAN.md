# Latency, range and power test plan

Purpose: get repeatable numbers for the multi-device benchmarking, so each firmware or hardware change can be compared with a baseline. Record every result in the table at the bottom.

## Rules for all tests

- Same firmware version, same battery charge (full), same mic gain and Wi-Fi channel for a whole series.
- Change one variable at a time.
- Run each case at least 5 times and record the median and worst case.
- Test with the device mounted on a helmet worn by a person. A bare board gives misleading range.
- Note the Wi-Fi environment: scan nearby networks and record the busiest channels.

## 1. End-to-end latency (mic to speaker)

Method: play a click or beep next to device A's mic. Record the click at the source and the click from device B's speaker on a two-channel recorder or a phone placed between them. Latency is the time offset between the two recordings.

Cases:
1. Duo mode, 2 devices, 1 m apart.
2. Mesh mode, 2 devices.
3. Mesh mode, 3 devices in a line (2 hops).
4. Mesh mode, 4 devices in a line (3 hops).
5. Each case above with Bluetooth music streaming on, and with it off.

Targets to agree on first (suggested): duo under 40 ms, mesh under 100 ms for 1 hop. Pick numbers that feel acceptable in a listening test, then hold the firmware to them.

## 2. Audio quality under load

- Packet loss: count dropouts over a 10-minute conversation, per case in section 1.
- Intelligibility: read a fixed word list from device A, have a listener at B write it down. Score the words right.
- Music interference: stream music during mesh talk and note any stutter in either path.

## 3. Range

For each case, walk apart in open line of sight until dropouts become annoying, then until the link breaks. Record both distances.

Cases: duo, mesh 1 hop, open vs. built-up area, helmet worn vs. on a table, two different Wi-Fi channels.

Record a GPS or measured distance. Repeat on the return walk to find reconnect distance (hysteresis).

## 4. Mesh behaviour

- Join time: power on a device and time how long until it hears the group.
- Self-healing: switch off the middle device in a 3-device line and time how long until the end devices reconnect (if they are in range of each other).
- Group size: add devices one at a time and note where quality drops.

## 5. Power

Measure battery current with a USB power meter or a bench supply in each mode:

| Mode | Display | Expected use |
|---|---|---|
| Idle, not connected | on / off | |
| Bluetooth music only | off | |
| Mesh idle, no one talking | off | |
| Mesh with continuous talking | off | |
| Mesh talking plus music | off | |

Then run the full battery down in the typical mode (mesh plus music) and record runtime in hours.

## Results table

| Date | FW version | HW rev | Test | Case | Median | Worst | Notes |
|---|---|---|---|---|---|---|---|
| | | | | | | | |
