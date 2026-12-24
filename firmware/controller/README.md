# Garden controller firmware

ESP-IDF, plain C, laid out like the reef C6: the decisions are pure functions
that build and run on a PC, and only thin drivers touch hardware.

| Part | State |
|---|---|
| `components/harvest_logic` | Done: zones, reservoirs, doses, soaks, locks, every stop, commands, and the MQTT payloads |
| `test/` | Done: behaviour tests with a simulated garden, and the payloads checked against `contract/` |
| Drivers (ADS1115, HX711 or RS485 probes, floats, MOSFET and expander outputs), flash storage, Wi-Fi and MQTT, OTA | Not started; waits on the sensor choice |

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
make test                  # host tests and the payload check (needs python3 + jsonschema)
python3 ../../tools/mutate_logic.py   # from here: breaks the logic 35 ways; every break must fail a test
```
