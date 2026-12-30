# MQTT API

Topics are under `harvest/<board>/` (for example `harvest/home-1/`); the
board's MQTT login is its board name. Topic list and status fields:
[../contract/README.md](../contract/README.md). Schemas:
`contract/schemas/`.

## Commands (`harvest/<board>/cmd`)

```json
{"v": 1, "id": "<id>", "cmd": "<name>", "args": {…}}
```

`id` is 1 to 36 characters matching `^[A-Za-z0-9_.:-]{1,36}$`: letters,
digits, underscore, dot, colon and hyphen.

| `cmd` | `args` | Does |
|---|---|---|
| `water_now` | `zone` 1-16, `s` seconds ≥ 1 | One manual dose; refused past the board's caps |
| `set` | `zone`, `key`, `value` (integer) | Changes one zone setting (keys below) |
| `set_name` | `zone`, `name` (1-23 printable characters, no `"` or `\`) | Renames a zone |
| `calibrate` | `sensor` 1-32, `cal_dry`, `cal_wet` (raw units) | Sets a probe's two points; refused when outside what the probe can read or too close together |
| `clear_lock` | `zone` 1-16 or `"all"` | Clears a no-rise or leak lock (a leak only clears while dry) |
| `stop` | none | Every pump off until `resume`; also turns off each area's heater and humidifier |
| `resume` | none | Ends a stop |
| `area_set` | `area` 1-4, `key`, `value` (integer) | Changes one grow area's setting (keys below) |
| `area_name` | `area`, `name` | Renames an area |
| `area_preset` | `area`, `phase` (`veg`, `flower`, `clone`, `dry`, `other`) | Loads starting values for that phase into the area (a place to begin tuning) |

Keys for `set`. A value outside its range is refused and the old value
stays: `on` with anything but 0 or 1, or `on` = 1 for a zone whose wiring
can't work, gives `bad_args`; the other keys give `over_limit`. An unknown key
or zone also gives `bad_args`; the ranges come from the hard limits in
`firmware/controller/components/harvest_logic/include/hv_limits.h`:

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

Keys for `area_set`. Each grow area has its own; ranges are the hard limits in
`hv_limits.h`. A value past them, or one that contradicts the area's other
settings (a target the area would cool away from, a lights-off temperature
below its too-hot limit, a humidity target within a band of its too-humid
limit), gives `over_limit` and nothing changes. `on` with anything but 0 or
1, or an unknown key or area, gives `bad_args`.

| Key | Meaning |
|---|---|
| `on` | 1 = the board runs this area's devices, 0 = all off |
| `phase` | Label only: 0 veg, 1 flower, 2 clone, 3 dry, 4 other |
| `light_on_min`, `light_min` | Lights on at this minute of the day (0-1439), for this many minutes (0 never, 1440 always); may run past midnight |
| `day_temp_c10`, `night_temp_c10` | Temperature targets in tenths of a degree C (100-320); day = the lights' on time |
| `temp_band_c10` | Heat below target minus band, cool above target plus band (3-50) |
| `day_rh`, `night_rh`, `rh_band` | Humidity targets and band, % |
| `max_temp_c10` | Too hot (200-380): heater off, AC, exhaust and fans on |
| `lights_cut_c10` | Lights off at this temperature (up to 400), back once below too hot and 10 min later |
| `max_rh` | Too humid (40-95): humidifier off, dehumidifier and exhaust on |
| `fan_mode`, `fan_on_min`, `fan_off_min` | Circulation fans: 0 always, 1 with the lights, 2 cycling on/off minutes |
| `exhaust_min_hour` | Fresh air: exhaust minutes at the start of every hour |

What always holds, whatever the settings, is in
`firmware/controller/components/harvest_logic/include/hv_climate.h`.

Examples (all in `contract/examples/valid/cmd/`):

```json
{"v":1,"id":"w1","cmd":"water_now","args":{"zone":1,"s":20}}
{"v":1,"id":"s1","cmd":"set","args":{"zone":1,"key":"water_below_pct","value":35}}
{"v":1,"id":"c1","cmd":"clear_lock","args":{"zone":"all"}}
{"v":1,"id":"x1","cmd":"stop"}
{"v":1,"id":"a1","cmd":"area_set","args":{"area":2,"key":"night_rh","value":40}}
{"v":1,"id":"a2","cmd":"area_preset","args":{"area":2,"phase":"flower"}}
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
| `stop` | `by`: `button`, `command` or `output_fault` |
| `resume` | none |

## Trying it by hand

Use a broker login allowed on `harvest/#` (the board's own login only reaches
its own topics; `harvest-exporter` can read; Home Assistant's login can send
commands).

Keep the login off the command line, where `ps` would show the password:
`mosquitto_sub` and `mosquitto_pub` read default options, one per line, from
`~/.config/mosquitto_sub` and `~/.config/mosquitto_pub`. Make both readable
only by you (`chmod 600`):

```
# ~/.config/mosquitto_sub  (a read-only login)
-h <broker>
-u harvest-exporter
-P <its password>
```

```
# ~/.config/mosquitto_pub  (a login that may send commands)
-h <broker>
-u <command login>
-P <its password>
```

```bash
# Everything from home-1
mosquitto_sub -v -t 'harvest/home-1/#'

# Is it up? (retained, answers at once)
mosquitto_sub -t 'harvest/home-1/avail' -C 1 -W 5

# Stop everything, then show the reply. Replies aren't retained, so the
# listener starts first and gets a second to connect.
mosquitto_sub -t 'harvest/home-1/reply' -C 1 -W 15 & sleep 1
mosquitto_pub -t 'harvest/home-1/cmd' -m '{"v":1,"id":"manual-stop","cmd":"stop"}'
wait
```

## Exporter metrics (port 9642)

`http://<host>:9642/metrics`. A board's readings drop 60 s after its last
status; messages that break the contract are counted and dropped.

| Group | Metrics |
|---|---|
| Board | `harvest_board_online`, `harvest_last_message_timestamp_seconds`, `harvest_uptime_seconds`, `harvest_stopped`, `harvest_leak`, `harvest_leak_latched`, `harvest_output_on`, `harvest_air_temperature_celsius`, `harvest_air_humidity_percent`, `harvest_air_co2_ppm` |
| Messages | `harvest_messages_total`, `harvest_messages_rejected_total`, `harvest_events_total` |
| Reservoirs | `harvest_reservoir_state` (ok, low, unknown) |
| Probes | `harvest_sensor_raw`, `harvest_sensor_percent`, `harvest_sensor_ok`, `harvest_sensor_age_seconds` |
| Zones | `harvest_zone_moisture_percent`, `harvest_zone_water_below_percent`, `harvest_zone_on`, `harvest_zone_state`, `harvest_zone_locked`, `harvest_zone_sensors_ok`, `harvest_zone_probes_disagree`, `harvest_zone_doses_today`, `harvest_zone_pump_seconds_today`, `harvest_dose_seconds_total`, `harvest_soak_results_total` |
| Sensor nodes | `harvest_node_heard`, `harvest_node_age_seconds`, `harvest_node_battery_volts`, `harvest_node_battery_level`, `harvest_node_missed_reports`, `harvest_node_rejected`, `harvest_unpaired_node_messages` |
| Sensor gateway | `harvest_gateway_node_heard`, `harvest_gateway_node_age_seconds`, `harvest_gateway_node_battery_volts`, `harvest_gateway_node_battery_level`, `harvest_gateway_node_temperature_celsius`, `harvest_gateway_node_missed_reports`, `harvest_gateway_node_rejected`, `harvest_gateway_unpaired_node_messages`, `harvest_gateway_probe_raw`, `harvest_gateway_probe_ok` (probe labels: `probe`, and `sensor`, the garden sensor it feeds) |

The gateway's metrics are kept apart from the controller's because the two
hear the same nodes on their own: a node the controller can't hear stops
its pots watering; one the gateway can't hear only stops its readings
reaching Ark.

## Sensor gateway readings (`harvest/<gateway>/readings`)

Retained, at once on every node report the gateway takes and every 30 s
between. Schema: `contract/schemas/harvest.readings.schema.json`. The
gateway takes no commands.

```bash
mosquitto_sub -t 'harvest/home-gw/#' -v
```
