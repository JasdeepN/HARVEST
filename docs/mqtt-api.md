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
| `stop` | none | Every pump off until `resume`; also turns off every heater and humidifier outlet |
| `resume` | none | Ends a stop |
| `area_set` | `area` 1-4, `key`, `value` (integer) | Changes one grow area's setting (keys below) |
| `area_name` | `area`, `name` | Renames an area |
| `area_preset` | `area`, `phase` (`veg`, `flower`, `clone`, `dry`, `other`) | Loads starting values for that phase into the area and every outlet in it (a place to begin tuning); hand modes and fan patterns stay |
| `outlet_set` | `outlet` 1-32, `key`, `value` | Changes one outlet's setting (keys below) |
| `outlet_name` | `outlet`, `name` | Renames an outlet |
| `rule_set` | `rule` 1-32, `outlet`, `action` (`on` or `off`), `when` (1-3 conditions), optional `on` (true/false), `hold_s` (0-3600) | Replaces rule n, or adds it when n is one past the last (rules below) |
| `rule_clear` | `rule` | Removes a rule; the ones after it move up |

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

Keys for `area_set`. An area is one space with one air sensor; its light
schedule sets day and night for every outlet in it, and its limits protect
them all. Ranges are the hard limits in `hv_limits.h`. A value past them, or
one that contradicts the rest (a lights-off temperature below the too-hot
limit, a too-hot limit at or below a running heater's setpoint), gives
`over_limit` and nothing changes. `on` with anything but 0 or 1, or an
unknown key or area, gives `bad_args`.

| Key | Meaning |
|---|---|
| `on` | 1 = the board runs this area's outlets, 0 = all off (hand modes too) |
| `phase` | Label only: 0 veg, 1 flower, 2 clone, 3 dry, 4 other |
| `light_on_min`, `light_min` | Lights on at this minute of the day (0-1439), for this many minutes (0 never, 1440 always); may run past midnight |
| `max_temp_c10` | Too hot (200-380): heaters off, AC, exhaust and fans on |
| `lights_cut_c10` | At this temperature (up to 400) everything but cooling is off, back once below too hot and 10 min later |
| `max_rh` | Too humid (40-95): humidifiers off, dehumidifiers and exhaust on |
| `vpd_on` | 1 = humidifiers, dehumidifiers and humidity-following exhausts aim at the humidity that gives the VPD target at the current temperature, instead of their own humidity setpoints |
| `vpd_day_x100`, `vpd_night_x100` | VPD target in hundredths of a kPa (30-250) |
| `leaf_offset_c10` | The leaf this much cooler than the air for VPD, tenths of a degree (0-50) |
| `settle_temp_c10`, `settle_rh_x10` | Settle while temperature (tenths of a degree) or humidity (tenths of a %) moves this much a minute or more, over the last 5 minutes; 0 = off (0-50) |
| `settle_s` | While settling, heaters, ACs, humidifiers, dehumidifiers, exhausts and rule-driven outlets don't start, for at most this long (0-1800); turning off and safety still happen at once |

An outlet is one plug channel or one of the board's own output channels, in
one area (that's wiring, set on the serial console). Each has its own role,
mode, setpoints and alarms. Keys for `outlet_set`; `role`, `mode`, `reading`
and `fan_mode` take a name, every other key an integer:

| Key | Meaning |
|---|---|
| `role` | `light`, `heater`, `ac`, `humidifier`, `dehumidifier`, `exhaust`, `fan` or `other`; loads that role's starting values for the area's phase and keeps the mode |
| `mode` | `auto`, `on` or `off`; on and off are by hand, and the safety rules still apply |
| `reading` | `temp`, `rh` or `co2`: what an exhaust follows (other roles are fixed: heater and AC temperature, humidifier and dehumidifier humidity) |
| `day_set`, `night_set` | Setpoint in tenths of the reading's unit: 0.1 C (100-320), 0.1 % (200-950), 0.1 ppm (4000-50000) |
| `band` | Heaters and humidifiers come on below setpoint minus band, AC, dehumidifiers and exhaust above setpoint plus band; off back at the setpoint |
| `fan_mode`, `fan_on_min`, `fan_off_min` | Fans: `always`, `with_lights`, or `cycle` on/off minutes |
| `fresh_air_min` | Exhaust: minutes at the start of every hour |
| `watts_min` | Alarm `no_power` when on for 2 min and drawing less (0 = off) |
| `watts_max` | Alarm `over_power` when drawing more (0 = off) |
| `max_on_min` | Alarm `on_too_long` when on longer without a break (0 = off) |

A heater whose setpoint isn't below its area's too-hot limit, or a
humidifier at or above its too-humid limit, is refused (`over_limit`).

Rules let any reading or outlet drive any outlet. A rule turns its outlet
on, or holds it off, while all its conditions hold. What decides an outlet,
first that applies: the safety rules, its mode on or off by hand, the first
rule in the list that drives it and applies, then its role's own setpoints.
So the list's order is priority. Each condition:

| Field | Meaning |
|---|---|
| `src` | `temp` (0.1 C), `rh` (0.1 %), `co2` (ppm), `vpd` (0.01 kPa), `temp_rate` (0.1 C a minute), `rh_rate` (0.1 % a minute), `day` (the light schedule, 1 or 0), `outlet_on` (1 or 0), `watts` (W), `moisture` (a plant's %) |
| `of` | The area (temp to day), outlet (outlet_on, watts) or zone (moisture), from 1 |
| `op` | `above` (at or above), `below` (at or below), `is` (for day and outlet_on only) |
| `value`, `band` | The limit, and how far back past it the reading must go before the condition stops holding (0 for `is`) |

A condition whose reading is missing (no air reading, no CO2 sensor, a plug
that doesn't measure, a plant with no working probe) doesn't hold. A rule
can't read its own outlet. `hold_s` keeps a rule applying at least that long
once it starts. A rule reading another rule's outlet sees it one step (a
second) later. Rules are settings: kept across a re-wire by outlet name,
and removed with an outlet that's unwired.

What always holds, whatever the settings, is in
`firmware/controller/components/harvest_logic/include/hv_climate.h`.

Examples (all in `contract/examples/valid/cmd/`):

```json
{"v":1,"id":"w1","cmd":"water_now","args":{"zone":1,"s":20}}
{"v":1,"id":"s1","cmd":"set","args":{"zone":1,"key":"water_below_pct","value":35}}
{"v":1,"id":"c1","cmd":"clear_lock","args":{"zone":"all"}}
{"v":1,"id":"x1","cmd":"stop"}
{"v":1,"id":"a1","cmd":"area_set","args":{"area":2,"key":"max_rh","value":60}}
{"v":1,"id":"a2","cmd":"area_preset","args":{"area":2,"phase":"flower"}}
{"v":1,"id":"o1","cmd":"outlet_set","args":{"outlet":3,"key":"role","value":"heater"}}
{"v":1,"id":"o2","cmd":"outlet_set","args":{"outlet":3,"key":"day_set","value":245}}
{"v":1,"id":"r1","cmd":"rule_set","args":{"rule":1,"outlet":4,"action":"on","when":[{"src":"temp","of":1,"op":"above","value":230,"band":5}]}}
{"v":1,"id":"r2","cmd":"rule_set","args":{"rule":2,"outlet":3,"action":"off","when":[{"src":"outlet_on","of":4,"op":"is","value":1}]}}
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
