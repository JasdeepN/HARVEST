# Garden controller firmware

ESP-IDF, plain C, laid out like the reef C6: the decisions are pure functions
that build and run on a PC, and only thin drivers touch hardware.

| Part | State |
|---|---|
| `components/harvest_logic` | Done: zones, reservoirs, doses, soaks, locks, every stop, commands, and the MQTT payloads |
| `components/harvest_logic/src/hv_nodes.c` | Done: battery sensor nodes paired by MAC, their reports into the sensor slots, repeats and replays dropped |
| `test/` | Done: behaviour tests with a simulated garden, the node side, and the payloads checked against `contract/` |
| ESP-NOW receive task (hands each message to `hv_nodes_rx`), node table and keys in flash | Not started; comes with the drivers |
| Drivers (floats, leak, stop button, MOSFET and expander outputs, SHT45, SCD41), flash storage, Wi-Fi and MQTT, OTA | Not started |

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

## Tests

```
make test                             # host tests and the payload check (needs python3 + jsonschema)
python3 ../../tools/mutate_logic.py   # breaks the controller, node and radio code on purpose; every break must fail a test
```
