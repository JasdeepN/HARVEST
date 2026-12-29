# Harvest

Soil-moisture watering for plants, built like the reef automation: an
ESP32-C6 board owns the pumps, valves and sensors and keeps its own safety
stops, and Ark (Mosquitto, Home Assistant, Prometheus, Pushover) gives the
dashboard, history and alerts. The build plan, with wiring diagrams and the
open questions, is in the Harvest build plan doc.

| Folder | What's in it |
|---|---|
| `contract/` | MQTT topics and the JSON schema for every message, with good and bad examples |
| `firmware/controller/` | The board's watering logic, its side of the sensor nodes, and their tests (drivers to come) |
| `firmware/node/` | Battery sensor node: its wake logic and tests, and the ESP-IDF program for the chip |
| `firmware/gateway/` | Sensor gateway: passes the nodes' readings to Ark, so the sensors work without the pump controller and the controller works without Ark |
| `firmware/components/hv_link/` | The radio message from a node to the controller and the gateway |
| `tools/` | The checks CI runs |
| `legacy/pi-app/` | The original Raspberry Pi app (Flask, MySQL), kept for reference. Don't run its watering: a crash mid-run leaves a pump on |

## Docs

- [docs/mqtt-api.md](docs/mqtt-api.md): commands, replies, events, metrics, and commands to try by hand
- [docs/operations.md](docs/operations.md): serial console, flashing, checking by hand, rollback

## Checks

```
pip install -r tools/requirements.txt
python3 tools/check_contract.py
make -C firmware/controller test
make -C firmware/node test
make -C firmware/gateway test
python3 tools/mutate_logic.py
```

Tests here follow one rule: a test has to be able to catch a real break.
