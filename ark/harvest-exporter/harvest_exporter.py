#!/usr/bin/env python3
"""Harvest MQTT exporter: the garden boards' and sensor gateways' MQTT
messages as Prometheus metrics.

It reads straight from Mosquitto, so history keeps recording while Home
Assistant is down. It follows every board under harvest/<board>/, so a second
board (the farm) shows up on its own. Every message is checked against the
contract's schemas first; one that fails is counted in
harvest_messages_rejected_total and nothing in it is used, so a renamed field
shows up as an alert instead of a blank chart. A status whose board name
doesn't match its topic is refused the same way.

A board's readings are dropped once its last good status is older than
HARVEST_STALE_S, so a silent board's last moisture can't keep firing (or keep
silencing) an alert. harvest_last_message_timestamp_seconds stays, and the
board-silent alert is built on it.

A sensor gateway publishes harvest/<gateway>/readings: what its battery
sensor nodes sent, with no watering. Those go to harvest_gateway_* metrics,
apart from the controller's harvest_node_* ones, because the two hear the
same nodes on their own and say different things when one goes quiet: a
node the controller can't hear stops its pots watering; a node the gateway
can't hear only stops its readings reaching Ark.
"""
import json
import logging
import os
import re
import sys
import threading
import time
from pathlib import Path

from jsonschema import Draft202012Validator

log = logging.getLogger("harvest-exporter")

KINDS = {"status": "harvest.status", "event": "harvest.event", "readings": "harvest.readings"}
SUBSCRIPTIONS = ["harvest/+/status", "harvest/+/event", "harvest/+/readings", "harvest/+/avail"]
_TOPIC = re.compile(r"^harvest/([A-Za-z0-9_-]{1,23})/(status|event|readings|avail)$")

ZONE_STATES = ("off", "idle", "dosing", "soaking", "locked")
RES_STATES = ("ok", "low", "unknown")
BATT_LEVELS = ("ok", "low", "critical")

# name -> (type, help). Every metric the exporter can emit is listed here.
METRICS = {
    "harvest_last_message_timestamp_seconds": ("gauge", "When the board's last status, or the gateway's last readings, arrived, Unix time"),
    "harvest_board_online": ("gauge", "1 while the board's availability says online, 0 after its last will"),
    "harvest_messages_total": ("counter", "Messages accepted, by board and kind"),
    "harvest_messages_rejected_total": ("counter", "Messages dropped: not JSON, or breaking the contract"),
    "harvest_uptime_seconds": ("gauge", "Board uptime"),
    "harvest_leak": ("gauge", "1 while the leak sensor reads wet; no sample when there's none fitted"),
    "harvest_leak_latched": ("gauge", "1 after a leak, until it's cleared"),
    "harvest_stopped": ("gauge", "1 while the board is stopped"),
    "harvest_output_on": ("gauge", "1 for each pump or valve channel that is on"),
    "harvest_air_temperature_celsius": ("gauge", "Air temperature"),
    "harvest_air_humidity_percent": ("gauge", "Relative humidity"),
    "harvest_air_co2_ppm": ("gauge", "CO2"),
    "harvest_reservoir_state": ("gauge", "1 for the reservoir float's state (ok, low, unknown), 0 for the others"),
    "harvest_sensor_raw": ("gauge", "Probe reading in its own units"),
    "harvest_sensor_percent": ("gauge", "Probe moisture, percent of its calibration"),
    "harvest_sensor_ok": ("gauge", "1 while the probe reads and its reading is fresh"),
    "harvest_sensor_age_seconds": ("gauge", "Age of the probe's reading"),
    "harvest_zone_moisture_percent": ("gauge", "The moisture the zone waters by"),
    "harvest_zone_water_below_percent": ("gauge", "The zone's threshold"),
    "harvest_zone_on": ("gauge", "1 while the zone is switched on"),
    "harvest_zone_state": ("gauge", "1 for the zone's state, 0 for the others"),
    "harvest_zone_locked": ("gauge", "1 while the zone is locked, labelled with why"),
    "harvest_zone_sensors_ok": ("gauge", "Working probes in the zone"),
    "harvest_zone_probes_disagree": ("gauge", "1 while two probes in the zone disagree"),
    "harvest_zone_doses_today": ("gauge", "Doses today"),
    "harvest_zone_pump_seconds_today": ("gauge", "Pump seconds today"),
    "harvest_node_heard": ("gauge", "1 once the node has reported since the board started"),
    "harvest_node_age_seconds": ("gauge", "Seconds since the node's last report"),
    "harvest_node_battery_volts": ("gauge", "Node battery; 0 means it couldn't read it"),
    "harvest_node_battery_level": ("gauge", "1 for the node's battery level (ok, low, critical), 0 for the others"),
    "harvest_node_missed_reports": ("gauge", "Reports in a row that didn't get through before the last one"),
    "harvest_node_rejected": ("gauge", "Messages from the node the board refused, since it started"),
    "harvest_unpaired_node_messages": ("gauge", "Messages from nodes the board isn't paired with, since it started"),
    "harvest_gateway_node_heard": ("gauge", "1 once the gateway has heard the node since it started"),
    "harvest_gateway_node_age_seconds": ("gauge", "Seconds since the gateway last heard the node"),
    "harvest_gateway_node_battery_volts": ("gauge", "Node battery as the gateway heard it; 0 means the node couldn't read it"),
    "harvest_gateway_node_battery_level": ("gauge", "1 for the node's battery level (ok, low, critical) as the gateway heard it"),
    "harvest_gateway_node_temperature_celsius": ("gauge", "The node's mix temperature"),
    "harvest_gateway_node_missed_reports": ("gauge", "Reports to the gateway in a row that didn't get through before the last one"),
    "harvest_gateway_node_rejected": ("gauge", "Messages from the node the gateway refused, since it started"),
    "harvest_gateway_unpaired_node_messages": ("gauge", "Messages from nodes the gateway isn't paired with, since it started"),
    "harvest_gateway_probe_raw": ("gauge", "A node probe's reading, ADC counts, as the gateway heard it"),
    "harvest_gateway_probe_ok": ("gauge", "1 while the node read the probe cleanly and the reading is fresh"),
    "harvest_events_total": ("counter", "Events by kind"),
    "harvest_dose_seconds_total": ("counter", "Seconds watered, by zone and manual or automatic"),
    "harvest_soak_results_total": ("counter", "Soak results by zone and whether moisture rose"),
}


def load_validators(schema_dir):
    out = {}
    for path in sorted(Path(schema_dir).glob("*.schema.json")):
        s = json.loads(path.read_text())
        out[s["$id"]] = Draft202012Validator(s)
    missing = set(KINDS.values()) - out.keys()
    if missing:
        raise SystemExit(f"contract schemas missing from {schema_dir}: {sorted(missing)}")
    return out


def _num(v):
    if v is None:
        return None
    if isinstance(v, bool):
        return 1.0 if v else 0.0
    return float(v)


def _put(out, metric, value, **labels):
    v = _num(value)
    if v is not None:
        out[(metric, tuple(sorted((k, str(x)) for k, x in labels.items())))] = v


def status_samples(board, s):
    out = {}
    b = {"board": board}
    _put(out, "harvest_uptime_seconds", s["uptime_s"], **b)
    _put(out, "harvest_leak", s["leak"], **b)   # null: no leak sensor fitted, no sample
    _put(out, "harvest_leak_latched", s["leak_latched"], **b)
    _put(out, "harvest_stopped", s["stopped"], **b)
    for ch in s["outputs_on"]:
        _put(out, "harvest_output_on", 1, channel=ch, **b)
    _put(out, "harvest_air_temperature_celsius", s["air"]["temp_c"], **b)
    _put(out, "harvest_air_humidity_percent", s["air"]["rh_pct"], **b)
    _put(out, "harvest_air_co2_ppm", s["air"]["co2_ppm"], **b)
    for r in s["reservoirs"]:
        state = "unknown" if r["low"] is None else ("low" if r["low"] else "ok")
        for st in RES_STATES:
            _put(out, "harvest_reservoir_state", st == state, reservoir=r["n"], name=r["name"], state=st, **b)
    for p in s["sensors"]:
        lab = {"sensor": p["n"], **b}
        _put(out, "harvest_sensor_raw", p["raw"], **lab)
        _put(out, "harvest_sensor_percent", p["pct"], **lab)
        _put(out, "harvest_sensor_ok", p["ok"], **lab)
        _put(out, "harvest_sensor_age_seconds", p["age_s"], **lab)
    for z in s["zones"]:
        lab = {"zone": z["n"], "name": z["name"], **b}
        _put(out, "harvest_zone_moisture_percent", z["moisture_pct"], **lab)
        _put(out, "harvest_zone_water_below_percent", z["water_below_pct"], **lab)
        _put(out, "harvest_zone_on", z["on"], **lab)
        for st in ZONE_STATES:
            _put(out, "harvest_zone_state", z["state"] == st, state=st, **lab)
        if z["lock"]:
            _put(out, "harvest_zone_locked", 1, reason=z["lock"], **lab)
        _put(out, "harvest_zone_sensors_ok", z["sensors_ok"], **lab)
        _put(out, "harvest_zone_probes_disagree", z["probes_disagree"], **lab)
        _put(out, "harvest_zone_doses_today", z["doses_today"], **lab)
        _put(out, "harvest_zone_pump_seconds_today", z["pump_s_today"], **lab)
    _put(out, "harvest_unpaired_node_messages", s["unpaired_node_msgs"], **b)
    for n in s["nodes"]:
        lab = {"node": n["n"], "name": n["name"], **b}
        _put(out, "harvest_node_heard", n["heard"], **lab)
        _put(out, "harvest_node_age_seconds", n["age_s"], **lab)
        if n["battery_mv"] is not None:
            _put(out, "harvest_node_battery_volts", n["battery_mv"] / 1000.0, **lab)
        if n["battery"] is not None:
            for lv in BATT_LEVELS:
                _put(out, "harvest_node_battery_level", n["battery"] == lv, level=lv, **lab)
        _put(out, "harvest_node_missed_reports", n["missed"], **lab)
        _put(out, "harvest_node_rejected", n["rejected"], **lab)
    return out


def readings_samples(board, s):
    out = {}
    b = {"board": board}
    _put(out, "harvest_gateway_unpaired_node_messages", s["unpaired_node_msgs"], **b)
    for n in s["nodes"]:
        lab = {"node": n["n"], "name": n["name"], **b}
        _put(out, "harvest_gateway_node_heard", n["heard"], **lab)
        _put(out, "harvest_gateway_node_age_seconds", n["age_s"], **lab)
        if n["battery_mv"] is not None:
            _put(out, "harvest_gateway_node_battery_volts", n["battery_mv"] / 1000.0, **lab)
        if n["battery"] is not None:
            for lv in BATT_LEVELS:
                _put(out, "harvest_gateway_node_battery_level", n["battery"] == lv, level=lv, **lab)
        _put(out, "harvest_gateway_node_temperature_celsius", n["temp_c"], **lab)
        _put(out, "harvest_gateway_node_missed_reports", n["missed"], **lab)
        _put(out, "harvest_gateway_node_rejected", n["rejected"], **lab)
        for p in n["probes"]:
            plab = {"probe": p["n"], "sensor": "" if p["sensor"] is None else p["sensor"], **lab}
            _put(out, "harvest_gateway_probe_raw", p["raw"], **plab)
            _put(out, "harvest_gateway_probe_ok", p["ok"], **plab)
    return out


class HarvestState:
    def __init__(self, validators, stale_s=60.0, clock=time.time):
        self.validators = validators
        self.stale_s = stale_s
        self.clock = clock
        self.lock = threading.Lock()
        self.status = {}      # board -> (received_at, samples)
        self.last_seen = {}   # board -> unix time
        self.online = {}      # board -> 0/1
        self.counters = {}

    def _count(self, name, labels, by=1.0):
        key = (name, tuple(sorted((k, str(v)) for k, v in labels.items())))
        self.counters[key] = self.counters.get(key, 0.0) + by

    def handle(self, topic, payload):
        m = _TOPIC.match(topic)
        if not m:
            return
        board, kind = m.groups()
        now = self.clock()
        with self.lock:
            if kind == "avail":
                text = payload.decode("utf-8", "replace").strip()
                if text in ("online", "offline"):
                    self.online[board] = 1.0 if text == "online" else 0.0
                    self._count("harvest_messages_total", {"board": board, "kind": kind})
                else:
                    self._count("harvest_messages_rejected_total", {"board": board, "kind": kind, "reason": "contract"})
                return
            for reason in ("json", "contract"):   # start at 0, so the first rejection is a visible increase
                self._count("harvest_messages_rejected_total", {"board": board, "kind": kind, "reason": reason}, 0.0)
            try:
                msg = json.loads(payload)
            except (ValueError, UnicodeDecodeError):
                self._count("harvest_messages_rejected_total", {"board": board, "kind": kind, "reason": "json"})
                return
            if kind in ("status", "readings"):
                self.last_seen[board] = now   # a board that sends anything is alive, even if the message is bad
            errors = list(self.validators[KINDS[kind]].iter_errors(msg))
            if not errors and kind in ("status", "readings") and msg["board"] != board:
                errors = ["board name doesn't match the topic"]
            if errors:
                self._count("harvest_messages_rejected_total", {"board": board, "kind": kind, "reason": "contract"})
                log.warning("%s: rejected: %s", topic, getattr(errors[0], "message", errors[0]))
                return
            self._count("harvest_messages_total", {"board": board, "kind": kind})
            if kind == "status":
                self.status[board] = (now, status_samples(board, msg))
            elif kind == "readings":
                self.status[board] = (now, readings_samples(board, msg))
            else:
                self._event(board, msg)

    def _event(self, board, e):
        self._count("harvest_events_total", {"board": board, "ev": e["ev"]})
        if e["ev"] == "dose_done":
            self._count("harvest_dose_seconds_total",
                        {"board": board, "zone": e["zone"], "manual": "true" if e["manual"] else "false"}, e["s"])
        elif e["ev"] == "soak_result":
            self._count("harvest_soak_results_total",
                        {"board": board, "zone": e["zone"], "rose": "true" if e["rose"] else "false"})

    def samples(self):
        now = self.clock()
        out = {}
        with self.lock:
            for board, t in self.last_seen.items():
                out[("harvest_last_message_timestamp_seconds", (("board", board),))] = t
            for board, v in self.online.items():
                out[("harvest_board_online", (("board", board),))] = v
            for board, (received, samples) in self.status.items():
                if now - received <= self.stale_s:
                    out.update(samples)
            out.update(self.counters)
        return out


class Collector:
    def __init__(self, state):
        self.state = state

    def collect(self):
        from prometheus_client.core import CounterMetricFamily, GaugeMetricFamily
        by_name = {}
        for (name, labels), value in self.state.samples().items():
            by_name.setdefault(name, []).append((labels, value))
        for name, rows in sorted(by_name.items()):
            kind, help_text = METRICS[name]
            names = sorted({k for labels, _ in rows for k, _ in labels})
            if kind == "counter":
                fam = CounterMetricFamily(name.removesuffix("_total"), help_text, labels=names)
            else:
                fam = GaugeMetricFamily(name, help_text, labels=names)
            for labels, value in sorted(rows):
                d = dict(labels)
                fam.add_metric([d.get(k, "") for k in names], value)
            yield fam


def main():
    logging.basicConfig(level=os.environ.get("LOG_LEVEL", "INFO"), format="%(asctime)s %(levelname)s %(message)s")
    import paho.mqtt.client as mqtt
    from prometheus_client import REGISTRY, start_http_server

    state = HarvestState(load_validators(os.environ.get("CONTRACT_DIR", "/contract/schemas")),
                         stale_s=float(os.environ.get("HARVEST_STALE_S", "60")))
    REGISTRY.register(Collector(state))
    start_http_server(int(os.environ.get("LISTEN_PORT", "9642")))
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="harvest-exporter")
    user = os.environ.get("MQTT_USER")
    if user:
        pw_file = os.environ.get("MQTT_PASSWORD_FILE")
        password = Path(pw_file).read_text().strip() if pw_file else os.environ.get("MQTT_PASSWORD", "")
        client.username_pw_set(user, password)

    def on_connect(c, userdata, flags, reason, props):
        if reason.is_failure:
            log.error("MQTT connect refused: %s", reason)
            return
        c.subscribe([(t, 0) for t in SUBSCRIPTIONS])

    client.on_connect = on_connect
    client.on_message = lambda c, u, m: state.handle(m.topic, m.payload)
    client.connect_async(os.environ.get("MQTT_HOST", "localhost"), int(os.environ.get("MQTT_PORT", "1883")))
    client.loop_forever(retry_first_connection=True)


if __name__ == "__main__":
    sys.exit(main())
