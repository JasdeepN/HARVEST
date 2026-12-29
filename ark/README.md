# Harvest on Ark

Harvest boards join the reef's services on Ark: the same Mosquitto, Home
Assistant, Prometheus, Grafana and Alertmanager. This folder holds Harvest's
part of each. Installed on Ark on Dec 25, 2026 (commit `d585e38`); see
[../docs/operations.md](../docs/operations.md) for checking and rolling back.

Home Assistant never decides whether a pump may run. The board keeps every
safety limit itself and refuses commands past them, so Ark going down only
loses the screens and the alerts, never the plants' safety.

| What | File | Goes on Ark as |
|---|---|---|
| Board logins and access | `mosquitto/harvest.acl` | appended to the broker's acl file, plus one `mosquitto_passwd` entry per board and for `harvest-exporter` |
| Exporter (MQTT to Prometheus, port 9642) | `harvest-exporter/`, `compose.yaml` | `docker compose up -d` here, with its MQTT password in `secrets/harvest-exporter-mqtt` |
| Scrape job | `prometheus/scrape-harvest.yml` | added under `scrape_configs` |
| Alert rules | `prometheus/harvest.rules.yml` | added under `rule_files` |
| Alert routes | `alertmanager/harvest-route.yml` | its routes first under `route.routes`, its receivers under `receivers`; needs a Pushover app token in `/etc/alertmanager/secrets/harvest_pushover_token` |
| Home Assistant cards and controls | `homeassistant/packages/harvest_home_1.yaml`, `homeassistant/dashboards/harvest_home_1.yaml` | the package in `config/packages/`, the dashboard as a YAML dashboard |
| Sensor gateway readings | `homeassistant/packages/harvest_home_gw.yaml`, `homeassistant/dashboards/harvest_home_gw.yaml`, the `home-gw` block in `mosquitto/harvest.acl` | the same way, plus one `mosquitto_passwd` entry for `home-gw` (not installed yet) |
| Grafana | `grafana/harvest-dashboard.json` | imported, with the Prometheus data source picked |

## Adding a board

1. Write its bench wiring in `homeassistant/wiring/<board>.json`: the same
   JSON you send the board over USB, without node keys.
2. `python3 homeassistant/make_package.py` writes its Home Assistant package
   and dashboard. Commit both; CI fails if they're out of date.
3. Copy the `home-1` block in `mosquitto/harvest.acl` under the new name.
   Each board logs in with its own board name.

A sensor gateway is added the same way: its wiring has `board` and `nodes`
and no zones, and `make_package.py` writes a readings-only package for it,
naming each probe after the plant it sits in when a controller's wiring has
the same node. Copy the `home-gw` block in the acl file.

Nothing else changes: the exporter, rules, routes and Grafana dashboard
cover every board.

## Alerts

Only a leak pages urgently (Pushover emergency priority, repeated until you
acknowledge it). Everything else is a normal notification, repeated daily
while it lasts: a board gone quiet, a zone locked, a reservoir low or
unreadable, a plant with no working probe, probes disagreeing, a sensor node
quiet, low on battery or sending bad messages, an unknown node, a stop left
on, hot air, a missing air sensor, or the exporter down. A sensor gateway
that stops hearing a node gets its own alert, worded so it isn't mistaken
for a pot that won't water; a low battery heard by both the controller and
the gateway is one alert. The 32 °C air limit
is a placeholder until you pick one.

## Tests

```
make -C firmware/controller test      # also writes the board's real status for home-1's wiring
make -C firmware/gateway test         # and the gateway's real readings for home-gw's
pip install -r ark/tests/requirements.txt
python3 -m pytest ark/tests
python3 tools/mutate_ark.py           # every deliberate break must fail a test
```

The broker and alert tests run the real `mosquitto`, `promtool` and `amtool`
(`apt install mosquitto prometheus prometheus-alertmanager`). They're
skipped on a machine without them, and required in CI.
