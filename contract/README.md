# MQTT contract

Every garden controller board publishes under its own name, `harvest/<board>/`
(for example `harvest/home-1/status` or `harvest/farm-1/status`). The board's
Mosquitto login is the same name, and the broker lets each board write only its
own topics. More plants than one board holds means another board, not a bigger
one.

| Topic | Payload | Retained | Notes |
|---|---|---|---|
| `harvest/<board>/status` | `harvest.status` schema | yes | Full state, every 5 s and on any change |
| `harvest/<board>/event` | `harvest.event` schema | no | One message per dose, soak result, lock, stop or boot |
| `harvest/<board>/cmd` | `cmd` schema | no | From Home Assistant; every command carries an `id` |
| `harvest/<board>/reply` | `reply` schema | no | `ok` true or false, the command's `id`, and a `reason` when refused |
| `harvest/<board>/avail` | plain `online` / `offline` | yes | `offline` is the board's last will |
| `harvest/<gateway>/readings` | `harvest.readings` schema | yes | From a sensor gateway: what its nodes sent, at once on every report and every 30 s |
| `harvest/<board>/climate` | `harvest.climate` schema | yes | Each grow area's air, VPD, rates, light day and limits, each outlet's role, mode, state and why (and the rule deciding it), alarms, settings and smart plug report, and the climate rules, every 5 s and when an outlet or alarm changes |
| `harvest/<board>/plant/<zone>` | `harvest.plant` schema | yes | From Home Assistant: the plant's own alert settings and last hand feed. For Ark's records and alerts; no board reads it |
| `harvest/<board>/tank/<reservoir>` | `harvest.tank` schema | yes | From Home Assistant: what's in the reservoir since its last fill. A nutrient mix makes every watering from it a feed |
| `harvest/<board>/plantstats/<zone>` | `harvest.plantstats` schema | yes | From Ark's exporter: how fast the pot dries, hours between waterings, waterings a day over the week, last feed, bigger-pot hint |

A sensor gateway (`firmware/gateway`) has its own name and login too, and
publishes only `readings` and `avail`. It takes no commands. Its nodes are
the same ones the controller hears on its own, so the two never depend on
each other. A probe's `sensor` is the garden sensor it feeds on the
controller, a label for naming it by plant; the gateway has no calibration,
so it sends raw readings only.

Rules, the same as the reef's:

- Every JSON payload has `v`, the schema version. A change that breaks readers bumps `v`.
- A reading the board doesn't have is `null`, never `0`.
- The board refuses any command that breaks its limits and says why in the
  reply. Home Assistant never assumes a command worked until the reply says `ok`.
- Zones, reservoirs, sensors and output channels are numbered from 1.

What the status describes:

- **Reservoirs**: one per kind of water (RODI, tap, nutrient mix), each with a
  low float. `low: null` means the float can't be read and counts as low.
- **Sensors**: each has a `type` and its own two calibration points, taken in
  its own pot: `cal_dry` when the plant needs water, `cal_wet` just after a
  full watering. `pct` is 0 at the dry point and 100 at the wet point. `raw`
  units by type: `capacitive` ADC counts, `rs485_vwc` volumetric water
  content x10, `load_cell` grams, `tensiometer` kPa x10.
- **Sensors** also carry `age_s`: a battery node's reading ages until its
  next report, and one older than 15 minutes counts as missing (`ok: false`).
- **Nodes**: battery sensor nodes paired with the board. `probes` lists the
  sensor slot each probe feeds. Until a node is heard after the board starts,
  its age and battery are `null`. `battery` is `low` from 3.5 V and
  `critical` from 3.3 V (the node then reports only every few hours to save
  the cell; `battery_mv: 0` means it couldn't read its battery). `missed` is
  how many reports in a row didn't get through before the last one; `dupes`
  counts repeats dropped; `unpaired_node_msgs` counts messages from a node
  that isn't in the table, often a MAC typed wrong.
- **Zones**: a group of plants watered together from one reservoir, with up to
  four sensors. `moisture_pct` is the median of three or four working ones;
  with two, their mean, or the wetter one when they're further apart than the
  zone allows (`probes_disagree: true`).

Which reservoir, pump, valve and sensors a zone uses is wiring, set at the
bench, so no command can change it. That's what keeps tap water away from a
zone set up for RODI.

## Check

```
pip install -r tools/requirements.txt
python3 tools/check_contract.py
```

Every valid example must pass and every invalid one must fail. The firmware's
host tests also write its real payloads, and `make -C firmware/controller test`
checks each of them against these schemas.
