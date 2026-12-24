# Garden controller firmware

ESP-IDF, plain C, laid out like the reef C6: the decisions are pure functions
that build and run on a PC, and only thin drivers touch hardware.

| Part | State |
|---|---|
| `components/harvest_logic` | Done: zones, reservoirs, doses, soaks, locks, every stop, commands, and the MQTT payloads |
| `components/harvest_logic/src/hv_nodes.c` | Done: battery sensor nodes paired by MAC, their reports into the sensor slots, repeats and replays dropped |
| `test/` | Done: behaviour tests with a simulated garden, the node side, and the payloads checked against `contract/` |
| `components/harvest_app` | Done: MQTT commands checked against the contract, the bench wiring, flash records, input debouncing, output checking, the air sensors' data, the clock |
| `main/` | Builds for the ESP32-C6 (ESP-IDF 5.4.5, warnings as errors); not yet run on a board: MCP23017 outputs, floats, leak, stop button, SHT45, SCD41, ESP-NOW, Wi-Fi, MQTT, serial console |
| Firmware updates over the network, the fan's hard temperature stop, wired probes | Not started (the flash layout already has two app slots for updates) |

## The model

- **Reservoir**: one kind of water with a low float. A zone only ever takes
  its own reservoir's water.
- **Zone**: plants watered together, 1 to 4 sensors. Three or four go by
  the median; two go by their mean when they agree and by the wetter one
  when they don't, so a probe pulled out of the pot can't flood it.
- **Sensors**: wired to the board or on battery sensor nodes. A reading
  older than 15 minutes counts as missing, so a quiet node stops its zones
  watering. Each probe has its own in-pot calibration and, optionally, a
  temperature correction measured on the bench.
- **Sensor nodes**: each node is paired by MAC address and each of its
  probes feeds one sensor slot. A report is taken only if its sequence
  number is newer than the last, so a lost ack's repeat or a recorded old
  report played back is dropped. After the board restarts nothing old is
  trusted until each node reports again. Battery, age and missed reports go
  to Ark in the status. Each node needs its own ESP-NOW key; set
  `CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM` to the number of nodes (the
  default allows 7).
- **Soak check**: the rise after a dose is judged only on readings taken
  after the dose ended, so a node asleep through the soak can't make a good
  dose look like no rise or trigger a second dose. The wait is bounded by
  the 15-minute reading age.
- **Outputs**: each zone names its pump channel and, on a shared manifold,
  its valve channel. A pump serves one zone at a time, and the board never
  runs more pumps at once than `max_pumps_at_once`. One pump per plant is
  just one zone per pump with no valve.

## Hard limits

In `hv_limits.h`, compile-time, so no setting or command can pass them:
16 zones, 4 reservoirs and 32 sensors per board, 4 pumps at once, a dose of
at most 120 s, 1800 pump-seconds per zone per day, 24 doses per zone per day,
a soak of at least 5 minutes. The dose, daily and pumps-at-once numbers are
placeholders until the pumps are chosen.

## Stops

- Reservoir low or unreadable: that reservoir's zones stop at once and refuse.
- Leak, if fitted: everything stops and every zone locks until cleared while dry.
- Stop button or stop command: everything stops until resumed.
- A zone that's dosed the set number of times with no rise in moisture locks.
- No working sensor: the zone doesn't auto-water.
- Locks, stops and daily counts are kept in flash across a reboot. Every
  output starts off, and a dose cut off by a reboot doesn't resume.

## Setting up a board

1. `idf.py menuconfig`, under "Harvest garden controller": Wi-Fi, the MQTT
   broker and login, the time zone, the ESP-NOW key shared with the nodes,
   and the pins if they differ from the build plan. Keep `sdkconfig` out of
   git: it holds the passwords.
2. Build and flash (only once you've decided to).
3. On the USB serial port, `wiring-set` and paste the bench wiring on one
   line (the format is in `components/harvest_app/include/hv_wiring.h`).
   Wiring that can't work is refused with the reason. The board restarts
   with every output off and every new zone off.
4. In Home Assistant: calibrate each probe, set each zone's settings, then
   switch the zones on one at a time.

Only the serial port changes the wiring; MQTT can only change settings.

## How the board keeps itself safe

- Every pump and valve MOSFET has a gate pull-down. The two MCP23017
  expanders are held in reset through boot, so nothing turns on before the
  board is ready, and the board holds them in reset again (and stops) if
  it can't write its outputs or read them back: twice in a row while a pump
  should be on. Resuming lets them out to try again.
- Floats, the leak sensor and the stop button are read every 50 ms, and
  any change is acted on at once. An input reads as unknown until it has
  settled after boot, and unknown is treated as unsafe. A reservoir with no
  float fitted counts as low, so its zones don't water.
- Locks, stop, leak and daily counts go to flash when they change (at once
  for a lock, leak or stop). Every flash record carries a CRC and a layout
  version, and one that fails either isn't used.
- A hung control loop is restarted by the watchdog after 5 s.
- Commands are read strictly: a retained command, duplicate keys, extra
  arguments or an id the contract doesn't allow are refused.

## Tests

```
make test                             # host tests and the payload check (needs python3 + jsonschema)
idf.py build                          # the chip program; CI builds it too
python3 ../../tools/mutate_logic.py   # breaks the controller, node and radio code on purpose; every break must fail a test
```
