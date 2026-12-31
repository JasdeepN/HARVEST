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

Grow areas: harvest/<board>/climate is each area's air, targets, and every
climate device's state (and its smart plug's own report) as
harvest_area_* and harvest_device_* metrics, dropped once stale like the
status.

Plants: Home Assistant keeps each plant's own settings and its last hand
feed on harvest/<board>/plant/<zone>, and what's in each reservoir since its
last fill on harvest/<board>/tank/<reservoir>, both retained. From those and
the board's dose and soak events the exporter works out how fast each pot
dries, how long it goes between waterings, how many waterings a day it has
needed over the last week, and when it was last fed and how strong. A
watering from a reservoir marked as nutrients counts as a feed with that
mix. It publishes that back for Home Assistant on
harvest/<board>/plantstats/<zone> (retained), and keeps it in STATE_FILE so
a restart doesn't lose the week.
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

KINDS = {"status": "harvest.status", "event": "harvest.event", "readings": "harvest.readings",
         "climate": "harvest.climate", "plant": "harvest.plant", "tank": "harvest.tank",
         "plantstats": "harvest.plantstats"}
SUBSCRIPTIONS = ["harvest/+/status", "harvest/+/event", "harvest/+/readings", "harvest/+/avail", "harvest/+/climate",
                 "harvest/+/plant/+", "harvest/+/tank/+"]
_TOPIC = re.compile(r"^harvest/([A-Za-z0-9_-]{1,23})/(status|event|readings|avail|climate)$")
_NUMBERED = re.compile(r"^harvest/([A-Za-z0-9_-]{1,23})/(plant|tank)/([1-9][0-9]?)$")
WEEK_S = 7 * 86400
PLANT_SETTINGS = ("pot_l", "dry_alert_pct", "max_waterings_day", "feed_every_days", "max_ec")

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
    "harvest_climate_last_message_timestamp_seconds": ("gauge", "When the board's last climate report arrived, Unix time"),
    "harvest_climate_clock_set": ("gauge", "1 once the board has the time (light schedules need it)"),
    "harvest_area_on": ("gauge", "1 while the grow area's climate control is on"),
    "harvest_area_phase": ("gauge", "1 for the area's phase label"),
    "harvest_area_temperature_celsius": ("gauge", "The area's air temperature"),
    "harvest_area_humidity_percent": ("gauge", "The area's relative humidity"),
    "harvest_area_co2_ppm": ("gauge", "The area's CO2, where it has a sensor"),
    "harvest_area_air_ok": ("gauge", "1 while the area's air reading is fresh enough for the board to use"),
    "harvest_area_air_age_seconds": ("gauge", "Age of the area's last good air reading"),
    "harvest_area_max_temperature_celsius": ("gauge", "The area's too-hot limit"),
    "harvest_area_lights_cut_celsius": ("gauge", "At this the board turns off everything in the area but cooling"),
    "harvest_area_max_humidity_percent": ("gauge", "The area's too-humid limit"),
    "harvest_area_day": ("gauge", "1 while the area's light schedule says on"),
    "harvest_area_heat_cut": ("gauge", "1 while the area's lights are held off for heat"),
    "harvest_area_vpd_kpa": ("gauge", "The area's vapour pressure deficit, with the leaf set cooler than the air"),
    "harvest_area_temperature_change_celsius_per_minute": ("gauge", "How fast the area's temperature moves, over 5 minutes"),
    "harvest_area_humidity_change_percent_per_minute": ("gauge", "How fast the area's humidity moves, over 5 minutes"),
    "harvest_area_settling": ("gauge", "1 while the area moves faster than its settle rate and outlets wait to start"),
    "harvest_area_vpd_mode": ("gauge", "1 while the area's humidity outlets follow its VPD target"),
    "harvest_area_vpd_target_kpa": ("gauge", "The area's VPD target now (day or night)"),
    "harvest_rule_applies": ("gauge", "1 while a climate rule's conditions hold (or its hold time runs)"),
    "harvest_outlet_on": ("gauge", "1 while the board wants the outlet on"),
    "harvest_outlet_reason": ("gauge", "1 for why the outlet is in its state"),
    "harvest_outlet_hand": ("gauge", "1 while the outlet is set on or off by hand"),
    "harvest_outlet_on_seconds": ("gauge", "How long the outlet has been on, 0 while off"),
    "harvest_outlet_alarm": ("gauge", "1 while the outlet's alarm is raised (no_power, over_power, on_too_long)"),
    "harvest_outlet_setpoint": ("gauge", "The setpoint the outlet follows now (day or night), in its reading's unit"),
    "harvest_outlet_watts_min": ("gauge", "Below this the outlet alarms while on, 0 = no alarm"),
    "harvest_outlet_watts_max": ("gauge", "Above this the outlet alarms, 0 = no alarm"),
    "harvest_outlet_plug_reachable": ("gauge", "1 while the outlet's smart plug answers the board"),
    "harvest_outlet_plug_on": ("gauge", "The smart plug's own report: 1 on, 0 off"),
    "harvest_outlet_watts": ("gauge", "Power the outlet's smart plug measures"),
    "harvest_plant_setting": ("gauge", "A plant's own setting from Home Assistant (0 switches an alert off)"),
    "harvest_plant_dryback_percent_per_hour": ("gauge", "How fast the pot dried between its last two waterings"),
    "harvest_plant_hours_between_waterings": ("gauge", "Hours between the plant's last two waterings"),
    "harvest_plant_waterings_per_day": ("gauge", "Waterings a day over the last week (or since tracking began)"),
    "harvest_plant_days_counted": ("gauge", "Days of waterings the per-day figure is over, up to 7"),
    "harvest_plant_upsize_hint": ("gauge", "1 when the plant has needed more waterings a day than its own limit over the last week"),
    "harvest_plant_last_fed_timestamp_seconds": ("gauge", "When the plant was last fed, by tank or by hand, Unix time"),
    "harvest_plant_last_fed_ec": ("gauge", "EC of the plant's last feed"),
    "harvest_tank_nutrients": ("gauge", "1 when the reservoir holds a nutrient mix"),
    "harvest_tank_ec": ("gauge", "EC of the reservoir's mix at its last fill"),
    "harvest_tank_ph": ("gauge", "pH of the reservoir's mix at its last fill"),
    "harvest_tank_filled_timestamp_seconds": ("gauge", "When the reservoir was last filled, Unix time"),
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


ALARMS = ("no_power", "over_power", "on_too_long")


def climate_samples(board, c):
    out = {}
    b = {"board": board}
    _put(out, "harvest_climate_clock_set", c["clock"], **b)
    areas = {}
    for a in c["areas"]:
        lab = {"grow_area": a["n"], "area_name": a["name"], **b}
        areas[a["n"]] = (a, lab)
        st = a["set"]
        _put(out, "harvest_area_on", a["on"], **lab)
        for ph in ("veg", "flower", "clone", "dry", "other"):
            _put(out, "harvest_area_phase", a["phase"] == ph, phase=ph, **lab)
        _put(out, "harvest_area_temperature_celsius", a["air"]["temp_c"], **lab)
        _put(out, "harvest_area_humidity_percent", a["air"]["rh_pct"], **lab)
        _put(out, "harvest_area_co2_ppm", a["air"]["co2_ppm"], **lab)
        _put(out, "harvest_area_air_ok", a["air"]["ok"], **lab)
        _put(out, "harvest_area_air_age_seconds", a["air"]["age_s"], **lab)
        _put(out, "harvest_area_max_temperature_celsius", st["max_temp_c10"] / 10, **lab)
        _put(out, "harvest_area_lights_cut_celsius", st["lights_cut_c10"] / 10, **lab)
        _put(out, "harvest_area_max_humidity_percent", st["max_rh"], **lab)
        _put(out, "harvest_area_day", a["day"], **lab)
        _put(out, "harvest_area_heat_cut", a["heat_cut"], **lab)
        _put(out, "harvest_area_vpd_kpa", a["air"]["vpd_kpa"], **lab)
        _put(out, "harvest_area_temperature_change_celsius_per_minute", a["air"]["temp_c_per_min"], **lab)
        _put(out, "harvest_area_humidity_change_percent_per_minute", a["air"]["rh_pct_per_min"], **lab)
        _put(out, "harvest_area_settling", a["settling"], **lab)
        _put(out, "harvest_area_vpd_mode", st["vpd_on"], **lab)
        _put(out, "harvest_area_vpd_target_kpa", (st["vpd_day_x100"] if a["day"] else st["vpd_night_x100"]) / 100, **lab)
    for o in c["outlets"]:
        a, alab = areas.get(o["area"], (None, {"grow_area": o["area"], "area_name": "", **b}))
        ol = {"outlet": o["n"], "outlet_name": o["name"], "role": o["role"], **alab}
        st = o["set"]
        _put(out, "harvest_outlet_on", o["on"], **ol)
        _put(out, "harvest_outlet_reason", 1, why=o["why"], **ol)
        _put(out, "harvest_outlet_hand", o["mode"] != "auto", **ol)
        _put(out, "harvest_outlet_on_seconds", o["for_s"] if o["on"] else 0, **ol)
        for al in ALARMS:
            _put(out, "harvest_outlet_alarm", al in o["alarms"], alarm=al, **ol)
        if o["role"] in ("heater", "ac", "humidifier", "dehumidifier", "exhaust"):
            # The setpoint it follows now, in its reading's own unit.
            day = a["day"] if a else True
            _put(out, "harvest_outlet_setpoint", (st["day_set"] if day else st["night_set"]) / 10,
                 reading=st["reading"], **ol)
        _put(out, "harvest_outlet_watts_min", st["watts_min"], **ol)
        _put(out, "harvest_outlet_watts_max", st["watts_max"], **ol)
        if "plug" in o:
            _put(out, "harvest_outlet_plug_reachable", o["reachable"], **ol)
            _put(out, "harvest_outlet_plug_on", o["plug_on"], **ol)
            _put(out, "harvest_outlet_watts", o["watts"], **ol)
    names = {o["n"]: o["name"] for o in c["outlets"]}
    for r in c["rules"]:
        _put(out, "harvest_rule_applies", r["applies"] and r["on"], rule=r["n"], action=r["action"],
             outlet_name=names.get(r["outlet"], str(r["outlet"])), **b)
    return out


class PlantRecord:
    """One plant's waterings and feeds, as the exporter follows them."""

    def __init__(self, first_seen):
        self.first_seen = first_seen
        self.dose_starts = []         # this week's watering start times
        self.last_after = None        # (time, moisture) at the end of the last soak
        self.pending_start = None     # the watering whose soak result is still to come
        self.prev_start = None
        self.dryback = None           # % per hour
        self.hours_between = None
        self.tank_fed = None          # (time, ec)

    def to_json(self):
        return dict(self.__dict__)

    @classmethod
    def from_json(cls, d):
        r = cls(d["first_seen"])
        for k, v in d.items():
            setattr(r, k, tuple(v) if k in ("last_after", "tank_fed") and v is not None else v)
        return r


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
        self.climate = {}     # board -> (received_at, samples)
        self.climate_seen = {}
        self.zones = {}       # (board, zone) -> {"name", "reservoir"} from the last status
        self.plants = {}      # (board, zone) -> plant settings message
        self.tanks = {}       # (board, reservoir) -> tank message
        self.records = {}     # (board, zone) -> PlantRecord
        self.published = {}   # topic -> payload last handed out

    def _count(self, name, labels, by=1.0):
        key = (name, tuple(sorted((k, str(v)) for k, v in labels.items())))
        self.counters[key] = self.counters.get(key, 0.0) + by

    def handle(self, topic, payload):
        m = _TOPIC.match(topic)
        n = None
        if m:
            board, kind = m.groups()
        else:
            m = _NUMBERED.match(topic)
            if not m:
                return
            board, kind, n = m.group(1), m.group(2), int(m.group(3))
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
            if not errors and kind in ("status", "readings", "climate") and msg["board"] != board:
                errors = ["board name doesn't match the topic"]
            if errors:
                self._count("harvest_messages_rejected_total", {"board": board, "kind": kind, "reason": "contract"})
                log.warning("%s: rejected: %s", topic, getattr(errors[0], "message", errors[0]))
                return
            self._count("harvest_messages_total", {"board": board, "kind": kind})
            if kind == "status":
                self.status[board] = (now, status_samples(board, msg))
                for z in msg["zones"]:
                    self.zones[(board, z["n"])] = {"name": z["name"], "reservoir": z["reservoir"]}
            elif kind == "climate":
                self.climate[board] = (now, climate_samples(board, msg))
                self.climate_seen[board] = now
            elif kind == "plant":
                self.plants[(board, n)] = msg
            elif kind == "tank":
                self.tanks[(board, n)] = msg
            elif kind == "readings":
                self.status[board] = (now, readings_samples(board, msg))
            else:
                self._event(board, msg)

    def _record(self, board, zone, now):
        r = self.records.get((board, zone))
        if r is None:
            r = self.records[(board, zone)] = PlantRecord(now)
        return r

    def _event(self, board, e):
        self._count("harvest_events_total", {"board": board, "ev": e["ev"]})
        now = self.clock()
        if e["ev"] == "dose_done":
            self._count("harvest_dose_seconds_total",
                        {"board": board, "zone": e["zone"], "manual": "true" if e["manual"] else "false"}, e["s"])
            r = self._record(board, e["zone"], now)
            start = now - e["s"]
            if r.prev_start is not None and start > r.prev_start:
                r.hours_between = (start - r.prev_start) / 3600
            r.prev_start = start
            r.pending_start = start
            r.dose_starts = [t for t in r.dose_starts if t > now - WEEK_S] + [start]
            zone = self.zones.get((board, e["zone"]))
            tank = self.tanks.get((board, zone["reservoir"])) if zone else None
            if tank and tank["nutrients"]:
                r.tank_fed = (now, tank["ec"])
        elif e["ev"] == "soak_result":
            self._count("harvest_soak_results_total",
                        {"board": board, "zone": e["zone"], "rose": "true" if e["rose"] else "false"})
            r = self._record(board, e["zone"], now)
            # Dry-back: from the end of the last soak down to where this
            # watering started, per hour.
            if r.last_after and r.pending_start and r.pending_start > r.last_after[0] and \
                    r.last_after[1] >= e["before_pct"]:
                r.dryback = (r.last_after[1] - e["before_pct"]) / ((r.pending_start - r.last_after[0]) / 3600)
            r.last_after = (now, e["after_pct"])
            r.pending_start = None

    def _plant_stats(self, board, zone, now):
        """What harvest/<board>/plantstats/<zone> carries, from the record,
        the plant's settings and its tank."""
        r = self.records.get((board, zone)) or PlantRecord(now)
        days = min(7.0, max(0.0, (now - r.first_seen) / 86400))
        week = [t for t in r.dose_starts if t > now - WEEK_S]
        per_day = len(week) / days if days >= 1 else None
        plant = self.plants.get((board, zone))
        fed = []
        if r.tank_fed:
            fed.append((r.tank_fed[0], r.tank_fed[1], "tank"))
        if plant and plant["last_feed"]:
            fed.append((plant["last_feed"]["at"], plant["last_feed"]["ec"], "hand"))
        last = max(fed) if fed else (None, None, None)
        limit = plant["max_waterings_day"] if plant else 0
        name = (self.zones.get((board, zone)) or {}).get("name", f"Zone {zone}")
        return {"v": 1, "zone": zone, "name": name,
                "dryback_pct_h": None if r.dryback is None else round(r.dryback, 2),
                "hours_between": None if r.hours_between is None else round(r.hours_between, 2),
                "waterings_per_day": None if per_day is None else round(per_day, 2),
                "days_counted": round(days, 2),
                "last_fed_at": None if last[0] is None else int(last[0]), "last_fed_ec": last[1], "last_fed_how": last[2],
                "upsize_hint": bool(per_day is not None and days >= 3 and limit > 0 and per_day > limit)}

    def plant_keys(self):
        return sorted(set(self.zones) | set(self.plants) | set(self.records))

    def to_publish(self):
        """(topic, payload) for each plant whose stats changed since last
        handed out. Each one is checked against the contract first."""
        now = self.clock()
        out = []
        with self.lock:
            for board, zone in self.plant_keys():
                msg = self._plant_stats(board, zone, now)
                if list(self.validators[KINDS["plantstats"]].iter_errors(msg)):
                    log.warning("plant stats for %s zone %s don't fit the contract; not sent", board, zone)
                    continue
                topic = f"harvest/{board}/plantstats/{zone}"
                payload = json.dumps(msg, sort_keys=True)
                if self.published.get(topic) != payload:
                    self.published[topic] = payload
                    out.append((topic, payload))
        return out

    def dump(self):
        with self.lock:
            return json.dumps({"v": 1, "records": [[b, z, r.to_json()] for (b, z), r in self.records.items()]})

    def load(self, text):
        d = json.loads(text)
        if d.get("v") != 1:
            return
        with self.lock:
            for b, z, r in d["records"]:
                self.records[(b, z)] = PlantRecord.from_json(r)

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
            for board, (received, samples) in self.climate.items():
                if received >= now - self.stale_s:
                    out.update(samples)
            for board, t in self.climate_seen.items():
                out[("harvest_climate_last_message_timestamp_seconds", (("board", board),))] = t
            for (board, n), t in self.tanks.items():
                lab = {"board": board, "reservoir": n}
                _put(out, "harvest_tank_nutrients", t["nutrients"], **lab)
                _put(out, "harvest_tank_ec", t["ec"], **lab)
                _put(out, "harvest_tank_ph", t["ph"], **lab)
                _put(out, "harvest_tank_filled_timestamp_seconds", t["filled_at"], **lab)
            for board, zone in self.plant_keys():
                st = self._plant_stats(board, zone, now)
                lab = {"board": board, "zone": zone, "name": st["name"]}
                plant = self.plants.get((board, zone))
                for k in PLANT_SETTINGS:
                    if plant:
                        _put(out, "harvest_plant_setting", plant[k], setting=k, **lab)
                _put(out, "harvest_plant_dryback_percent_per_hour", st["dryback_pct_h"], **lab)
                _put(out, "harvest_plant_hours_between_waterings", st["hours_between"], **lab)
                _put(out, "harvest_plant_waterings_per_day", st["waterings_per_day"], **lab)
                _put(out, "harvest_plant_days_counted", st["days_counted"], **lab)
                _put(out, "harvest_plant_upsize_hint", st["upsize_hint"], **lab)
                if st["last_fed_at"] is not None:
                    _put(out, "harvest_plant_last_fed_timestamp_seconds", st["last_fed_at"], how=st["last_fed_how"], **lab)
                    _put(out, "harvest_plant_last_fed_ec", st["last_fed_ec"], **lab)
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
    state_file = os.environ.get("STATE_FILE")
    if state_file and Path(state_file).exists():
        try:
            state.load(Path(state_file).read_text())
        except (ValueError, KeyError, TypeError) as e:
            log.error("%s couldn't be read, starting the plant records afresh: %s", state_file, e)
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
    client.loop_start()
    # Plant stats out every 30 s (only those that changed), and the records
    # saved so a restart keeps the week.
    while True:
        time.sleep(30)
        if client.is_connected():
            for topic, payload in state.to_publish():
                client.publish(topic, payload, qos=1, retain=True)
        if state_file:
            try:
                tmp = Path(state_file + ".tmp")
                tmp.write_text(state.dump())
                tmp.replace(state_file)
            except OSError as e:
                log.error("couldn't save the plant records to %s: %s", state_file, e)


if __name__ == "__main__":
    sys.exit(main())
