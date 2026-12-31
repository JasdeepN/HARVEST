# Operations: console, flashing, checking by hand, rollback

## State (Dec 25, 2026)

- Firmware: written and tested on a PC, builds for the ESP32-C6 in CI. Not
  yet run on a board or flashed.
- Ark side (`ark/`): installed on Ark on Dec 25 from commit `d585e38`, for
  board `home-1`. Home Assistant's MQTT integration was added the same day.
  Nothing is sending data yet, since no board is running.
- Sensor gateway (Dec 29, branch `feat/sensor-gateway`): firmware and its
  Ark side written and tested; not on Ark, not flashed. Its console is the
  same as below, with the gateway wiring (`../firmware/gateway/README.md`)
  and `status` printing the last readings message.

- Grow areas, outlets, smart plugs and plant records (Dec 30-31, branch
  `feat/areas-climate`): written and tested, builds for the ESP32-C6. Not on
  Ark, not flashed. Each area can have any number of outlets, each set from
  Home Assistant as a device (role) with its own setpoints and alarms. Ark's
  own wiring (`ark/homeassistant/wiring/home-1.json`) has no areas yet:
  they're added once the outlets in each area are known. Rules (any reading
  or outlet turns any outlet on or holds it off, in priority order), a VPD
  mode and a settle time per area are set from Home Assistant: the "Set a
  climate rule" script, with the rules listed in words on the Grow areas
  page. The stored format changed, so a board flashed with this needs
  `wiring-set` again.

## Smart plugs

The board runs its own Wi-Fi network for the plugs (menuconfig: plug network
name and password, and the router's channel). On each Shelly plug (Gen2 or
later): join that network, leave the plug's own login off, set its power-on
state to off for a heater or humidifier, and put its MAC in the wiring's
`plugs`. Each plug channel (or board output channel) that runs something is
an entry in `outlets`, with its area. Its role and settings are then changed
from Home Assistant and kept across a re-wire, matched by the outlet's
name; a plug no outlet uses is kept off. The board finds it by MAC in its DHCP leases. Heater and humidifier
plugs get a self-off timer (90 s) with every "on"; the board renews it every
20 s. On the bench, check that a renewal keeps the plug on past 90 s, and
that unplugging the board turns the plug off within 90 s.

## Serial console (USB)

The only way to change a board's wiring. Open it with `idf.py -p <port> monitor`
from `firmware/controller`.

| Command | Does |
|---|---|
| `help` | Lists the commands |
| `wiring` | Prints the bench wiring |
| `wiring-set` | Asks `Paste the wiring JSON on one line:`; paste it and press Enter. Sets the wiring and restarts with every output and every new zone off. Wiring that can't work is refused with the reason. Format: `components/harvest_app/include/hv_wiring.h`; `ark/homeassistant/wiring/home-1.json` is a worked example |
| `status` | Prints the last status message |

## Building and flashing

Settings (Wi-Fi, broker and login, time zone, the ESP-NOW key, pins) are in
`idf.py menuconfig`, written to `sdkconfig`. Keep `sdkconfig` out of git, since
it holds passwords.

```bash
cd firmware/controller
make test              # host tests first; also checks the payloads against contract/
idf.py build
idf.py -p <port> flash monitor
```

The same for a sensor node in `firmware/node` and the sensor gateway in
`firmware/gateway`. Flash only once you've decided to; the first boot has
everything off.

A sensors-only bench test is nodes and a gateway, no controller: set only
the gateway's MAC on each node, give the gateway its wiring, and its
`status` command, `harvest/<gateway>/readings` and Home Assistant show each
probe's raw reading. Add the controller's MAC to the nodes later; the
gateway keeps working unchanged.

## Checking by hand

| Check | How | Good result |
|---|---|---|
| Board alive | `status` on the console, or `harvest/<board>/avail` ([mqtt-api.md](mqtt-api.md)) | a status line; `online` |
| Commands reach it | send `stop`, then `resume` | two replies with `"ok":true`, and `stop` / `resume` events |
| A zone waters | `water_now` with a few seconds, pump in a bucket | a `dose_done` event, the output on for that long, `doses_today` up by one |
| A stop holds | press the stop button | everything off; `water_now` replies `stopped` |
| A low reservoir holds | lift the float out of the water | that reservoir's zones stop and refuse with `reservoir_low` |
| Exporter | `curl -s <host>:9642/metrics \| grep harvest_board_online` | `1` for the board |
| Alerts | Prometheus → Alerts | Harvest rules loaded; only a leak pages urgently |
| Tests | the commands in [../README.md](../README.md) and [../ark/README.md](../ark/README.md#tests) | all pass |

## Rollback

- **Firmware**: the board has two app slots, but network updates aren't
  written yet, so roll back by flashing the earlier build over USB. Locks,
  stops and daily counts are kept in flash with a CRC and a layout version;
  a record that fails either isn't used.
- **Ark side**: the installer appended lines to existing files and backed up
  each one first. Restoring those backups and reloading the service undoes
  it; the exporter stops with `docker compose down` in its folder.
  Locations are in the private reef-controller repo's `docs/ark.md`.
- **Code**: revert the commit; CI checks every push.
