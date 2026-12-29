# Developer docs

For checking Harvest by hand. Written from `feat/c6-controller` on Dec 25, 2026.

| Page | What's in it |
|---|---|
| [mqtt-api.md](mqtt-api.md) | Every command with its arguments, reply reasons, events, the exporter's metrics, and `mosquitto_sub` / `mosquitto_pub` lines to try |
| [operations.md](operations.md) | The serial console, flashing, checking a board and the Ark side, and rolling back |

Other pages: [../contract/README.md](../contract/README.md) (topics and what
the status means), [../firmware/controller/README.md](../firmware/controller/README.md)
(the controller's logic, limits and stops),
[../firmware/node/README.md](../firmware/node/README.md) (sensor nodes),
[../firmware/gateway/README.md](../firmware/gateway/README.md) (sensor gateway),
[../ark/README.md](../ark/README.md) (the Ark config files and tests).

Ark's own addresses, paths and passwords aren't in this public repo. They're
in the private reef-controller repo's `docs/ark.md`.
