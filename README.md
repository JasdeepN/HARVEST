# Harvest

Soil-moisture watering for plants, built like the reef automation: an
ESP32-C6 board owns the pumps, valves and sensors and keeps its own safety
stops, and Ark (Mosquitto, Home Assistant, Prometheus, Pushover) gives the
dashboard, history and alerts. The build plan, with wiring diagrams and the
open questions, is in the Harvest build plan doc.

| Folder | What's in it |
|---|---|
| `contract/` | MQTT topics and the JSON schema for every message, with good and bad examples |
| `firmware/controller/` | The board's watering logic and its tests (drivers to come) |
| `tools/` | The checks CI runs |
| `legacy/pi-app/` | The original Raspberry Pi app (Flask, MySQL), kept for reference. Don't run its watering: a crash mid-run leaves a pump on |

## Checks

```
pip install -r tools/requirements.txt
python3 tools/check_contract.py
make -C firmware/controller test
python3 tools/mutate_logic.py
```

Tests here follow one rule: a test has to be able to catch a real break.
