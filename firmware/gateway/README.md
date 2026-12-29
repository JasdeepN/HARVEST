# Sensor gateway

A bare ESP32-C6 that passes the battery sensor nodes' readings to Ark over
MQTT, and does nothing else. It never waters and takes no commands.

Each node sends every report to the garden controller and to the gateway,
each on its own, so neither depends on the other:

- **Sensors alone**: nodes and a gateway put the readings in Home Assistant
  and Grafana with no pump hardware at all.
- **Pumps alone**: the controller hears the nodes itself, so it keeps
  watering when the gateway, Wi-Fi or Ark is down.
- **Battery**: the nodes stay on ESP-NOW; the second receiver adds a few
  milliseconds per wake, not a Wi-Fi join.

| Part | State |
|---|---|
| `components/harvest_gateway` | Done: wiring, readings message, when to publish; tested on the PC |
| `test/test_gateway.c` | Done: wiring kept and refused, reports taken once, stale and flagged probes, nulls before a node is heard, a real node's wake into the gateway, and Ark's `home-gw` wiring |
| `main/` | Written for ESP-IDF 5.4.5; CI builds it for the ESP32-C6. Not yet run on a board |

Pairing and the replay check are the controller's own code (`hv_nodes.c`):
a node is known by its MAC and its own 16-character key, and a report whose
sequence number isn't newer than the last one taken is dropped.

## What it sends

`harvest/<board>/readings`, retained: the `harvest.readings` schema in
`contract/`. Sent at once for every report taken, and every 30 s between, so
a quiet node's age keeps growing on Ark. Each probe carries its raw reading,
whether the node read it cleanly and the reading is under 15 minutes old
(`ok`), and the garden sensor number it feeds on the controller (`sensor`),
so Home Assistant can name it after its plant. A flagged probe keeps its raw
value so it can be seen. Before a node is heard, its values are `null`.

`harvest/<board>/avail`: `online`, and `offline` as the last will.

The gateway doesn't calibrate: moisture percent comes from the controller,
which holds each probe's dry and wet points. Raw readings are enough to see
the probes respond, follow trends, and pick calibration points.

## Setting up

1. `idf.py menuconfig`, under "Harvest sensor gateway": Wi-Fi, the broker,
   the MQTT login (the gateway's board name, `home-gw` on Ark), and the
   ESP-NOW key shared with the nodes. Keep `sdkconfig` out of git.
2. Build and flash (only once you've decided to).
3. On the USB serial port, `wiring-set` and paste one line: the
   controller's `nodes` block with the gateway's own board name.

   ```json
   {"v":1,"board":"home-gw","nodes":[{"name":"Bench","mac":"40:4c:ca:01:02:03","key":"16 characters!!","probes":[1,2,3,4,5,6,7,8]}]}
   ```

   `probes` lists, for each probe on the node, the garden sensor number it
   feeds (or `null`). A key may be left out for a node already paired. The
   gateway keeps the keys in its own flash and restarts.
4. On each node, set the gateway's MAC in menuconfig beside the
   controller's. `esptool` prints a chip's MAC when you flash it.

Console commands: `wiring` (no keys), `wiring-set`, `status` (the last
readings message).

## Tests and build

```
make test        # gateway tests, then every readings message against the contract
idf.py build     # the chip program (ESP-IDF 5.4.5); CI builds it too
```
