# MQTT API

Topics are under `harvest/<board>/` (for example `harvest/home-1/`); the
board's MQTT login is its board name. Topic list and status fields:
[../contract/README.md](../contract/README.md). Schemas:
`contract/schemas/`.

## Commands (`harvest/<board>/cmd`)

```json
{"v": 1, "id": "<1-36 of A-Z a-z 0-9 _ . : ->", "cmd": "<name>", "args": {…}}
```

| `cmd` | `args` | Does |
|---|---|---|
| `water_now` | `zone` 1-16, `s` seconds ≥ 1 | One manual dose; refused past the board's caps |
| `set` | `zone`, `key`, `value` (integer) | Changes one zone setting (keys below) |
| `set_name` | `zone`, `name` (1-23 printable characters, no `"` or `\`) | Renames a zone |
| `calibrate` | `sensor` 1-32, `cal_dry`, `cal_wet` (raw units) | Sets a probe's two points; refused when outside what the probe can read or too close together |
| `clear_lock` | `zone` 1-16 or `"all"` | Clears a no-rise or leak lock (a leak only clears while dry) |
| `stop` | none | Everything off until `resume` |
| `resume` | none | Ends a stop |

Keys for `set`, each clamped by the board to its hard limits
(`firmware/controller/components/harvest_logic/include/hv_limits.h`):

| Key | Meaning |
|---|---|
| `on` | 1 = auto-water this zone, 0 = off |
| `water_below_pct` | Dose when moisture is below this (0-100) |
| `dose_s` | Seconds per dose |
| `soak_s` | Seconds to wait after a dose before judging it |
| `hour_from`, `hour_to` | Hours it may water (0-23); equal means all day; may wrap past midnight |
| `max_doses_day` | Doses per day |
| `no_rise_limit` | Doses in a row without a rise before the zone locks |
| `min_rise_pct` | How much moisture must rise for a dose to count |

Which reservoir, pump, valve and probes a zone uses is wiring: it's set only
on the serial console ([operations.md](operations.md)), never by MQTT.

Examples (all in `contract/examples/valid/cmd/`):

```json
{"v":1,"id":"w1","cmd":"water_now","args":{"zone":1,"s":20}}
{"v":1,"id":"s1","cmd":"set","args":{"zone":1,"key":"water_below_pct","value":35}}
{"v":1,"id":"c1","cmd":"clear_lock","args":{"zone":"all"}}
{"v":1,"id":"x1","cmd":"stop"}
```

## Replies (`harvest/<board>/reply`)

`{"v":1,"id":"<same id>","ok":true}`, or `"ok":false` with `reason`:
`unknown_cmd`, `bad_args`, `over_limit`, `busy`, `locked`, `reservoir_low`,
`leak`, `stopped`, `daily_cap`. Home Assistant treats nothing as done until
the reply says `ok`.

## Events (`harvest/<board>/event`)

The field is `ev`.

| `ev` | Fields |
|---|---|
| `boot` | `reason` (`power_on`, `software`, `panic`, `watchdog`, `brownout`, `other`), `fw` |
| `dose_done` | `zone`, `s` (0-120), `manual`, `cut_short` |
| `soak_result` | `zone`, `before_pct`, `after_pct`, `rose` |
| `lock` | `zone`, `lock` (`no_rise` or `leak`) |
| `lock_cleared` | `zone` |
| `stop`, `resume` | by `button`, `command` or `output_fault` |

## Trying it by hand

Use a broker login allowed on `harvest/#` (the board's own login only reaches
its own topics; `harvest-exporter` can read; Home Assistant's login can send
commands). Keep passwords in a file, not on the command line.

```bash
# Everything from home-1
mosquitto_sub -h <broker> -u harvest-exporter -P "$(cat <password file>)" -v -t 'harvest/home-1/#'

# Is it up?
mosquitto_sub -h <broker> -u harvest-exporter -P "$(cat <password file>)" -t 'harvest/home-1/avail' -C 1 -W 5

# Stop everything, then read the reply
mosquitto_pub -h <broker> -u <command login> -P "$(cat <password file>)" \
  -t 'harvest/home-1/cmd' -m '{"v":1,"id":"manual-stop","cmd":"stop"}'
```

## Exporter metrics (port 9642)

`http://<host>:9642/metrics`. A board's readings drop 60 s after its last
status; messages that break the contract are counted and dropped.

| Group | Metrics |
|---|---|
| Board | `harvest_board_online`, `harvest_last_message_timestamp_seconds`, `harvest_uptime_seconds`, `harvest_stopped`, `harvest_leak`, `harvest_leak_latched`, `harvest_output_on`, `harvest_air_temperature_celsius`, `harvest_air_humidity_percent` |
| Messages | `harvest_messages_total`, `harvest_messages_rejected_total`, `harvest_events_total` |
| Reservoirs | `harvest_reservoir_state` (ok, low, unknown) |
| Probes | `harvest_sensor_raw`, `harvest_sensor_percent`, `harvest_sensor_ok`, `harvest_sensor_age_seconds` |
| Zones | `harvest_zone_moisture_percent`, `_water_below_percent`, `_on`, `_state`, `_locked`, `_sensors_ok`, `_probes_disagree`, `_doses_today`, `_pump_seconds_today`, plus `harvest_dose_seconds_total`, `harvest_soak_results_total` |
| Sensor nodes | `harvest_node_heard`, `_age_seconds`, `_battery_volts`, `_battery_level`, `_missed_reports`, `_rejected`, `harvest_unpaired_node_messages` |
