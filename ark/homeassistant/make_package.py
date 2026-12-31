#!/usr/bin/env python3
"""Home Assistant package and dashboard for one Harvest board or sensor
gateway, from its bench wiring (the same JSON it takes on its serial port,
keys left out). A wiring with zones is a garden controller; one with only
nodes is a sensor gateway, whose probes are named after the plants they sit
in when a controller's wiring has the same node. Run after changing one:

    python3 ark/homeassistant/make_package.py ark/homeassistant/wiring/home-1.json

and commit what it writes. CI fails if the committed files differ from what
this would write, so the dashboard can't drift from the wiring.

Home Assistant never decides whether a pump may run: it shows, switches
zones on and off, sets thresholds and asks for a dose. The board refuses
anything past its limits and says why on harvest/<board>/reply, which the
last automation here shows as a notification.
"""
import json
import re
import sys
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
CMD_ID = "ha-{{ now().timestamp() | round(2) }}"


def slug(s):
    return re.sub(r"[^a-z0-9]+", "_", s.lower()).strip("_")


def cmd(body):
    """A command payload template: the board's contract, with a fresh id."""
    return '{"v":1,"id":"' + CMD_ID + '",' + body + "}"


def build(w):
    board = w["board"]
    b = slug(board)
    status, avail, cmd_topic = f"harvest/{board}/status", f"harvest/{board}/avail", f"harvest/{board}/cmd"
    dev = {"identifiers": [f"harvest_{b}"], "name": f"Harvest {board}", "model": "ESP32-C6 garden controller"}
    av = [{"topic": avail}]
    sensors, binaries, switches, numbers, buttons = [], [], [], [], []
    scripts, automations = {}, []

    def ent(lst, eid, name, device, **kw):
        lst.append({"name": name, "unique_id": eid.split(".", 1)[1], "default_entity_id": eid,
                    "device": device, "availability": av, **kw})

    def reading(eid, name, device, tpl, **kw):
        ent(sensors, eid, name, device, state_topic=status, value_template=tpl, expire_after=30, **kw)

    def flag(eid, name, device, tpl, **kw):
        ent(binaries, eid, name, device, state_topic=status, value_template=tpl, expire_after=30, **kw)

    # ---- the board ----
    flag(f"binary_sensor.harvest_{b}_leak", "Leak", dev,
         "{{ 'ON' if value_json.leak else 'OFF' }}", device_class="moisture")
    flag(f"binary_sensor.harvest_{b}_leak_latched", "Leak lock", dev,
         "{{ 'ON' if value_json.leak_latched else 'OFF' }}", device_class="problem")
    flag(f"binary_sensor.harvest_{b}_stopped", "Stopped", dev,
         "{{ 'ON' if value_json.stopped else 'OFF' }}", device_class="problem")
    reading(f"sensor.harvest_{b}_air_temperature", "Air temperature", dev, "{{ value_json.air.temp_c }}",
            device_class="temperature", unit_of_measurement="°C", state_class="measurement")
    reading(f"sensor.harvest_{b}_air_humidity", "Air humidity", dev, "{{ value_json.air.rh_pct }}",
            device_class="humidity", unit_of_measurement="%", state_class="measurement")
    reading(f"sensor.harvest_{b}_co2", "CO2", dev, "{{ value_json.air.co2_ppm }}",
            device_class="carbon_dioxide", unit_of_measurement="ppm", state_class="measurement")
    for i, name in enumerate(w["reservoirs"]):
        # An unreadable float (null) counts as low, as it does on the board.
        flag(f"binary_sensor.harvest_{b}_reservoir_{i + 1}_low", f"{name} low", dev,
             "{{ 'OFF' if value_json.reservoirs[%d].low == false else 'ON' }}" % i, device_class="problem",
             json_attributes_topic=status,
             json_attributes_template="{{ {'unreadable': value_json.reservoirs[%d].low is none} | tojson }}" % i)
    ent(buttons, f"button.harvest_{b}_stop", "Stop everything", dev, command_topic=cmd_topic,
        command_template=cmd('"cmd":"stop"'))
    ent(buttons, f"button.harvest_{b}_resume", "Resume", dev, command_topic=cmd_topic,
        command_template=cmd('"cmd":"resume"'))
    ent(buttons, f"button.harvest_{b}_clear_all_locks", "Clear all locks", dev, command_topic=cmd_topic,
        command_template=cmd('"cmd":"clear_lock","args":{"zone":"all"}'))

    # ---- probes ----
    for k in range(len(w["sensors"])):
        reading(f"sensor.harvest_{b}_probe_{k + 1}", f"Probe {k + 1}", dev, "{{ value_json.sensors[%d].pct }}" % k,
                unit_of_measurement="%", state_class="measurement", icon="mdi:water-percent")
        reading(f"sensor.harvest_{b}_probe_{k + 1}_raw", f"Probe {k + 1} raw", dev,
                "{{ value_json.sensors[%d].raw }}" % k, state_class="measurement", entity_category="diagnostic",
                json_attributes_topic=status,
                json_attributes_template="{{ {'cal_dry': value_json.sensors[%d].cal_dry, 'cal_wet': value_json.sensors[%d].cal_wet, 'age_s': value_json.sensors[%d].age_s} | tojson }}" % (k, k, k))

    # ---- sensor nodes ----
    for n, node in enumerate(w.get("nodes", [])):
        reading(f"sensor.harvest_{b}_node_{n + 1}_battery", f"{node['name']} node battery", dev,
                "{{ (value_json.nodes[%d].battery_mv / 1000) | round(2) if value_json.nodes[%d].battery_mv is not none else None }}" % (n, n),
                device_class="voltage", unit_of_measurement="V", state_class="measurement")
        reading(f"sensor.harvest_{b}_node_{n + 1}_battery_level", f"{node['name']} node battery level", dev,
                "{{ value_json.nodes[%d].battery }}" % n, device_class="enum", options=["ok", "low", "critical"])
        reading(f"sensor.harvest_{b}_node_{n + 1}_last_report", f"{node['name']} node last report", dev,
                "{{ value_json.nodes[%d].age_s }}" % n, device_class="duration", unit_of_measurement="s",
                entity_category="diagnostic")

    # ---- zones ----
    for i, z in enumerate(w["zones"]):
        n = i + 1
        zd = {"identifiers": [f"harvest_{b}_zone_{n}"], "name": z["name"], "via_device": f"harvest_{b}"}
        base = f"harvest_{b}_zone_{n}"
        reading(f"sensor.{base}_moisture", "Moisture", zd, "{{ value_json.zones[%d].moisture_pct }}" % i,
                unit_of_measurement="%", state_class="measurement", icon="mdi:water-percent")
        reading(f"sensor.{base}_state", "State", zd, "{{ value_json.zones[%d].state }}" % i,
                device_class="enum", options=["off", "idle", "dosing", "soaking", "locked"])
        reading(f"sensor.{base}_doses_today", "Doses today", zd, "{{ value_json.zones[%d].doses_today }}" % i,
                state_class="measurement", icon="mdi:water-pump")
        flag(f"binary_sensor.{base}_locked", "Locked", zd,
             "{{ 'ON' if value_json.zones[%d].lock else 'OFF' }}" % i, device_class="problem",
             json_attributes_topic=status,
             json_attributes_template="{{ {'reason': value_json.zones[%d].lock} | tojson }}" % i)
        flag(f"binary_sensor.{base}_no_probe", "No working probe", zd,
             "{{ 'ON' if value_json.zones[%d].sensors_ok == 0 else 'OFF' }}" % i, device_class="problem")
        flag(f"binary_sensor.{base}_probes_disagree", "Probes disagree", zd,
             "{{ 'ON' if value_json.zones[%d].probes_disagree else 'OFF' }}" % i, device_class="problem")
        ent(switches, f"switch.{base}_on", "Watering on", zd, state_topic=status,
            value_template="{{ 'ON' if value_json.zones[%d].on else 'OFF' }}" % i, command_topic=cmd_topic,
            command_template=cmd('"cmd":"set","args":{"zone":%d,"key":"on","value":{{ 1 if value == \'ON\' else 0 }}}' % n))
        ent(numbers, f"number.{base}_water_below", "Water below", zd, state_topic=status,
            value_template="{{ value_json.zones[%d].water_below_pct }}" % i, command_topic=cmd_topic,
            command_template=cmd('"cmd":"set","args":{"zone":%d,"key":"water_below_pct","value":{{ value | int }}}' % n),
            min=0, max=100, step=1, unit_of_measurement="%", mode="box")
        ent(numbers, f"number.{base}_dose", "Dose", zd, state_topic=status,
            value_template="{{ value_json.zones[%d].dose_s }}" % i, command_topic=cmd_topic,
            command_template=cmd('"cmd":"set","args":{"zone":%d,"key":"dose_s","value":{{ value | int }}}' % n),
            min=1, max=120, step=1, unit_of_measurement="s", mode="box")
        ent(buttons, f"button.{base}_clear_lock", "Clear lock", zd, command_topic=cmd_topic,
            command_template=cmd('"cmd":"clear_lock","args":{"zone":%d}' % n))
        scripts[f"{base}_water_now"] = {
            "alias": f"Water {z['name']} now",
            "icon": "mdi:watering-can",
            "fields": {"seconds": {"name": "Seconds", "default": 10, "required": True,
                                   "selector": {"number": {"min": 1, "max": 120, "unit_of_measurement": "s"}}}},
            "sequence": [{"action": "mqtt.publish", "data": {
                "topic": cmd_topic,
                "payload": cmd('"cmd":"water_now","args":{"zone":%d,"s":{{ seconds | int }}}' % n)}}],
        }

    scripts[f"harvest_{b}_calibrate"] = {
        "alias": f"Calibrate a Harvest {board} probe",
        "description": "Dry: the raw reading when the plant needs water. Wet: just after a full watering. Each probe's raw reading is on its raw sensor.",
        "icon": "mdi:tune",
        "fields": {
            "probe": {"name": "Probe", "required": True,
                      "selector": {"number": {"min": 1, "max": len(w["sensors"]), "mode": "box"}}},
            "dry": {"name": "Dry point", "required": True, "selector": {"number": {"min": 0, "max": 65535, "mode": "box"}}},
            "wet": {"name": "Wet point", "required": True, "selector": {"number": {"min": 0, "max": 65535, "mode": "box"}}},
        },
        "sequence": [{"action": "mqtt.publish", "data": {
            "topic": cmd_topic,
            "payload": cmd('"cmd":"calibrate","args":{"sensor":{{ probe | int }},"cal_dry":{{ dry | int }},"cal_wet":{{ wet | int }}}')}}],
    }
    automations.append({
        "id": f"harvest_{b}_refused",
        "alias": f"Harvest {board}: say when a command is refused",
        "triggers": [{"trigger": "mqtt", "topic": f"harvest/{board}/reply"}],
        "conditions": [{"condition": "template", "value_template": "{{ trigger.payload_json.ok == false }}"}],
        "actions": [{"action": "persistent_notification.create", "data": {
            "title": f"Harvest {board} refused a command",
            "message": "{{ trigger.payload_json.reason | replace('_', ' ') }}",
            "notification_id": f"harvest_{b}_refused"}}],
    })

    helpers = {"input_number": {}, "input_datetime": {}, "input_text": {}, "input_boolean": {}}
    selects = []
    plants(w, board, b, helpers, scripts, automations, sensors, binaries)
    tanks(w, board, b, helpers, scripts, automations)
    if w.get("areas"):
        areas(w, board, b, sensors, binaries, switches, numbers, selects, buttons)
        rules(w, board, b, sensors, scripts)

    mqtt = {"sensor": sensors, "binary_sensor": binaries, "switch": switches, "number": numbers, "button": buttons}
    if selects:
        mqtt["select"] = selects
    package = {"mqtt": mqtt, "script": scripts, "automation": automations, **{k: v for k, v in helpers.items() if v}}

    # ---- dashboard ----
    def eid(x):
        return x["default_entity_id"]

    cards = [{"type": "entities", "title": f"Harvest {board}", "entities":
              [f"binary_sensor.harvest_{b}_leak", f"binary_sensor.harvest_{b}_leak_latched",
               f"binary_sensor.harvest_{b}_stopped",
               *[f"binary_sensor.harvest_{b}_reservoir_{i + 1}_low" for i in range(len(w["reservoirs"]))],
               f"sensor.harvest_{b}_air_temperature", f"sensor.harvest_{b}_air_humidity", f"sensor.harvest_{b}_co2",
               f"button.harvest_{b}_stop", f"button.harvest_{b}_resume", f"button.harvest_{b}_clear_all_locks"]}]
    for i, z in enumerate(w["zones"]):
        base = f"harvest_{b}_zone_{i + 1}"
        cards.append({"type": "vertical-stack", "cards": [
            {"type": "entities", "title": z["name"], "state_color": True, "entities": [
                f"sensor.{base}_moisture", f"sensor.{base}_state", f"switch.{base}_on", f"number.{base}_water_below",
                f"number.{base}_dose", f"sensor.{base}_doses_today", f"binary_sensor.{base}_locked",
                f"binary_sensor.{base}_no_probe", f"binary_sensor.{base}_probes_disagree",
                {"entity": f"script.{base}_water_now", "name": "Water now"},
                f"button.{base}_clear_lock"]},
            {"type": "entities", "title": f"{z['name']}: drying and feeding", "state_color": True, "entities": [
                f"sensor.{base}_dryback", f"sensor.{base}_hours_between", f"sensor.{base}_waterings_per_day",
                f"binary_sensor.{base}_pot_too_small", f"sensor.{base}_last_fed", f"sensor.{base}_last_fed_ec",
                {"entity": f"script.{base}_record_feed", "name": "Record a feed"},
                *[f"input_number.{base}_{k}" for k, *_ in PLANT_NUMBERS]]},
            {"type": "history-graph", "hours_to_show": 72, "entities": [
                f"sensor.{base}_moisture", f"number.{base}_water_below"]},
        ]})
    cards.append({"type": "entities", "title": "Probes and sensor nodes", "entities": [
        *[f"sensor.harvest_{b}_probe_{k + 1}" for k in range(len(w["sensors"]))],
        *[x for n in range(len(w.get("nodes", []))) for x in (
            f"sensor.harvest_{b}_node_{n + 1}_battery", f"sensor.harvest_{b}_node_{n + 1}_battery_level",
            f"sensor.harvest_{b}_node_{n + 1}_last_report")],
        f"script.harvest_{b}_calibrate"]})
    cards.append({"type": "entities", "title": "Reservoirs: last fill", "entities": [
        *[x for i in range(len(w["reservoirs"])) for x in (
            f"input_boolean.harvest_{b}_res_{i + 1}_nutrients", f"input_datetime.harvest_{b}_res_{i + 1}_filled",
            f"input_number.harvest_{b}_res_{i + 1}_ec", f"input_number.harvest_{b}_res_{i + 1}_ph",
            {"entity": f"script.harvest_{b}_res_{i + 1}_log_fill", "name": f"Log a fill of {w['reservoirs'][i]}"})]]})
    views = [{"title": "Garden", "path": "garden", "cards": cards}]
    if w.get("areas"):
        views.append({"title": "Grow areas", "path": "areas", "cards": area_cards(w, b)})
    dashboard = {"title": f"Harvest {board}", "views": views}
    return package, dashboard


# ---- plants: their own alert settings, hand feeds, and Ark's drying record ----

# key, name, max, step, unit: each plant's own settings. 0 switches an alert off.
PLANT_NUMBERS = [
    ("pot_l", "Pot size", 500, 0.5, "L"),
    ("dry_alert_pct", "Alert when drier than", 100, 1, "%"),
    ("max_waterings_day", "Most waterings a day before a bigger pot", 24, 0.5, None),
    ("feed_every_days", "Feed every", 90, 1, "d"),
    ("max_ec", "Strongest feed", 10, 0.1, "EC"),
]
FEED_NUMBERS = {"ec": (10, 0.05, "EC"), "ph": (14, 0.1, "pH"), "ml_per_l": (100, 0.5, "ml/L")}
# Plain characters only, no quotes or backslashes: the contract's note pattern.
NOTE_PATTERN = "^[ -!#-\\[\\]-~]*$"
CLEAN_NOTE = "{{ (note or '') | regex_replace('[^ -!#-\\\\[\\\\]-~]', '') | truncate(60, true, '') }}"


def plants(w, board, b, helpers, scripts, automations, sensors, binaries):
    for i, z in enumerate(w["zones"]):
        n = i + 1
        base = f"harvest_{b}_zone_{n}"
        zd = {"identifiers": [f"harvest_{b}_zone_{n}"], "name": z["name"], "via_device": f"harvest_{b}"}
        for key, name, hi, step, unit in PLANT_NUMBERS:
            helpers["input_number"][f"{base}_{key}"] = {
                "name": f"{z['name']} {name.lower()}", "min": 0, "max": hi, "step": step, "mode": "box",
                **({"unit_of_measurement": unit} if unit else {})}
        for key, (hi, step, unit) in FEED_NUMBERS.items():
            helpers["input_number"][f"{base}_last_feed_{key}"] = {
                "name": f"{z['name']} last hand feed {key.replace('_per_l', '/L')}", "min": 0, "max": hi,
                "step": step, "mode": "box", "unit_of_measurement": unit}
        helpers["input_datetime"][f"{base}_last_feed"] = {"name": f"{z['name']} last hand feed", "has_date": True,
                                                         "has_time": True}
        helpers["input_text"][f"{base}_last_feed_note"] = {"name": f"{z['name']} last hand feed note", "max": 60,
                                                          "pattern": NOTE_PATTERN}
        scripts[f"{base}_record_feed"] = {
            "alias": f"Record a feed for {z['name']}",
            "description": "A feed given by hand. Waterings from a reservoir marked as a nutrient mix are recorded by themselves.",
            "icon": "mdi:flask-outline",
            "fields": {
                "ec": {"name": "EC", "required": True, "default": 1.2,
                       "selector": {"number": {"min": 0, "max": 10, "step": 0.05, "mode": "box"}}},
                "ph": {"name": "pH", "required": True, "default": 6.0,
                       "selector": {"number": {"min": 0, "max": 14, "step": 0.1, "mode": "box"}}},
                "ml_per_l": {"name": "ml per litre", "required": True, "default": 2,
                             "selector": {"number": {"min": 0, "max": 100, "step": 0.5, "mode": "box"}}},
                "note": {"name": "What it was", "required": False, "default": "", "selector": {"text": {}}},
            },
            "sequence": [
                *[{"action": "input_number.set_value", "target": {"entity_id": f"input_number.{base}_last_feed_{k}"},
                   "data": {"value": "{{ %s }}" % k}} for k in FEED_NUMBERS],
                {"action": "input_text.set_value", "target": {"entity_id": f"input_text.{base}_last_feed_note"},
                 "data": {"value": CLEAN_NOTE}},
                # Last, so the automation below sends the whole feed at once.
                {"action": "input_datetime.set_datetime", "target": {"entity_id": f"input_datetime.{base}_last_feed"},
                 "data": {"timestamp": "{{ now().timestamp() | int }}"}},
            ],
        }
        watched = [f"input_number.{base}_{k}" for k, *_ in PLANT_NUMBERS] + [f"input_datetime.{base}_last_feed"]
        automations.append({
            "id": f"{base}_publish_plant",
            "alias": f"Harvest {board}: send {z['name']}'s settings and last feed to Ark",
            "description": "Retained, so Ark has them after a restart. The board doesn't use them.",
            "mode": "queued",
            "triggers": [{"trigger": "state", "entity_id": watched},
                         {"trigger": "homeassistant", "event": "start"}],
            "actions": [{"action": "mqtt.publish", "data": {
                "topic": f"harvest/{board}/plant/{n}", "retain": True, "payload": plant_payload(base)}}],
        })
        st = f"harvest/{board}/plantstats/{n}"

        def stat(lst, eid, name, tpl, **kw):
            lst.append({"name": name, "unique_id": eid.split(".", 1)[1], "default_entity_id": eid, "device": zd,
                        "state_topic": st, "value_template": tpl, **kw})
        stat(sensors, f"sensor.{base}_dryback", "Dries per hour", "{{ value_json.dryback_pct_h }}",
             unit_of_measurement="%/h", state_class="measurement", icon="mdi:water-minus")
        stat(sensors, f"sensor.{base}_hours_between", "Hours between waterings", "{{ value_json.hours_between }}",
             unit_of_measurement="h", state_class="measurement", icon="mdi:timer-sand")
        stat(sensors, f"sensor.{base}_waterings_per_day", "Waterings a day (last week)",
             "{{ value_json.waterings_per_day }}", state_class="measurement", icon="mdi:water-sync",
             json_attributes_topic=st, json_attributes_template="{{ {'days_counted': value_json.days_counted} | tojson }}")
        stat(sensors, f"sensor.{base}_last_fed", "Last fed",
             "{{ value_json.last_fed_at | timestamp_custom('%Y-%m-%dT%H:%M:%S+00:00', false) "
             "if value_json.last_fed_at is not none else None }}",
             device_class="timestamp", json_attributes_topic=st,
             json_attributes_template="{{ {'how': value_json.last_fed_how} | tojson }}")
        stat(sensors, f"sensor.{base}_last_fed_ec", "Last feed EC", "{{ value_json.last_fed_ec }}",
             state_class="measurement", icon="mdi:flask-outline")
        stat(binaries, f"binary_sensor.{base}_pot_too_small", "Pot may be too small",
             "{{ 'ON' if value_json.upsize_hint else 'OFF' }}", device_class="problem")


def plant_payload(base):
    """contract/schemas/harvest.plant, from the plant's helpers."""
    def num(entity, as_int=False):
        return "states('%s') | float(0)%s" % (entity, " | int" if as_int else "")
    settings = ", ".join("'%s': %s" % (k, num(f"input_number.{base}_{k}", k in ("dry_alert_pct", "feed_every_days")))
                         for k, *_ in PLANT_NUMBERS)
    note = f"input_text.{base}_last_feed_note"
    return ("{% set at = state_attr('input_datetime." + base + "_last_feed', 'timestamp') %}"
            "{% set fed = {'at': at | int, "
            + ", ".join("'%s': %s" % (k, num(f"input_number.{base}_last_feed_{k}")) for k in FEED_NUMBERS) +
            ", 'note': states('" + note + "') if states('" + note + "') not in ('unknown', 'unavailable') else ''}"
            " if at and at | int >= 1735689600 else none %}"
            "{{ {'v': 1, " + settings + ", 'last_feed': fed} | tojson }}")


def tanks(w, board, b, helpers, scripts, automations):
    for i, name in enumerate(w["reservoirs"]):
        n = i + 1
        base = f"harvest_{b}_res_{n}"
        helpers["input_boolean"][f"{base}_nutrients"] = {"name": f"{name} holds a nutrient mix", "icon": "mdi:flask"}
        for key, (hi, step, unit) in FEED_NUMBERS.items():
            helpers["input_number"][f"{base}_{key}"] = {"name": f"{name} mix {key.replace('_per_l', '/L')}", "min": 0,
                                                       "max": hi, "step": step, "mode": "box", "unit_of_measurement": unit}
        helpers["input_datetime"][f"{base}_filled"] = {"name": f"{name} last filled", "has_date": True, "has_time": True}
        helpers["input_text"][f"{base}_note"] = {"name": f"{name} mix note", "max": 60, "pattern": NOTE_PATTERN}
        scripts[f"{base}_log_fill"] = {
            "alias": f"Log a fill of {name}",
            "description": "With a nutrient mix, every watering from this reservoir counts as a feed with this mix.",
            "icon": "mdi:water-plus",
            "fields": {
                "nutrients": {"name": "Nutrient mix", "required": True, "default": False, "selector": {"boolean": {}}},
                "ec": {"name": "EC", "required": True, "default": 0,
                       "selector": {"number": {"min": 0, "max": 10, "step": 0.05, "mode": "box"}}},
                "ph": {"name": "pH", "required": True, "default": 6.0,
                       "selector": {"number": {"min": 0, "max": 14, "step": 0.1, "mode": "box"}}},
                "ml_per_l": {"name": "ml per litre", "required": True, "default": 0,
                             "selector": {"number": {"min": 0, "max": 100, "step": 0.5, "mode": "box"}}},
                "note": {"name": "What's in it", "required": False, "default": "", "selector": {"text": {}}},
            },
            "sequence": [
                {"action": "input_boolean.turn_{{ 'on' if nutrients else 'off' }}",
                 "target": {"entity_id": f"input_boolean.{base}_nutrients"}},
                *[{"action": "input_number.set_value", "target": {"entity_id": f"input_number.{base}_{k}"},
                   "data": {"value": "{{ %s }}" % k}} for k in FEED_NUMBERS],
                {"action": "input_text.set_value", "target": {"entity_id": f"input_text.{base}_note"},
                 "data": {"value": CLEAN_NOTE}},
                {"action": "input_datetime.set_datetime", "target": {"entity_id": f"input_datetime.{base}_filled"},
                 "data": {"timestamp": "{{ now().timestamp() | int }}"}},
            ],
        }
        automations.append({
            "id": f"{base}_publish_tank",
            "alias": f"Harvest {board}: send what's in {name} to Ark",
            "mode": "queued",
            "triggers": [{"trigger": "state", "entity_id": [f"input_datetime.{base}_filled",
                                                            f"input_boolean.{base}_nutrients"]},
                         {"trigger": "homeassistant", "event": "start"}],
            "conditions": [{"condition": "template", "value_template":
                            "{{ (state_attr('input_datetime.%s_filled', 'timestamp') or 0) | int >= 1735689600 }}" % base}],
            "actions": [{"action": "mqtt.publish", "data": {
                "topic": f"harvest/{board}/tank/{n}", "retain": True, "payload": tank_payload(base)}}],
        })


def tank_payload(base):
    """contract/schemas/harvest.tank, from the reservoir's helpers."""
    note = f"input_text.{base}_note"
    return ("{{ {'v': 1, 'nutrients': is_state('input_boolean." + base + "_nutrients', 'on'), "
            "'filled_at': state_attr('input_datetime." + base + "_filled', 'timestamp') | int, "
            + ", ".join("'%s': states('input_number.%s_%s') | float(0)" % (k, base, k) for k in FEED_NUMBERS) +
            ", 'note': states('" + note + "') if states('" + note + "') not in ('unknown', 'unavailable') else ''}"
            " | tojson }}")


# ---- grow areas ----

ROLES = ["light", "heater", "ac", "humidifier", "dehumidifier", "exhaust", "fan", "other"]
MODES = ["auto", "on", "off"]
READINGS = ["temp", "rh", "co2"]
WHYS = ["area_off", "target", "schedule", "fresh_air", "hand", "too_hot", "too_humid", "no_air", "no_clock",
        "stopped", "leak", "interlock", "min_time", "rule", "settling"]
PHASES = ["veg", "flower", "clone", "dry", "other"]
FAN_MODES = ["always", "with_lights", "cycle"]
# key, entity suffix, name, min, max, step, unit, board units per unit shown.
# The ranges are the board's hard limits (hv_limits.h); the board also
# refuses a value that contradicts the area's other settings or an outlet's
# setpoint, which shows as a notification.
AREA_NUMBERS = [
    ("light_on_min", "lights_on_at", "Lights on at", 0, 23.75, 0.25, "h", 60),
    ("light_min", "light_hours", "Light hours", 0, 24, 0.25, "h", 60),
    ("max_temp_c10", "too_hot_at", "Too hot at", 20, 38, 0.5, "°C", 10),
    ("lights_cut_c10", "lights_off_at", "Everything but cooling off at", 20, 40, 0.5, "°C", 10),
    ("max_rh", "too_humid_at", "Too humid at", 40, 95, 1, "%", 1),
    ("vpd_day_x100", "vpd_day", "VPD by day", 0.3, 2.5, 0.05, "kPa", 100),
    ("vpd_night_x100", "vpd_night", "VPD at night", 0.3, 2.5, 0.05, "kPa", 100),
    ("leaf_offset_c10", "leaf_cooler_by", "Leaf cooler than air by", 0, 5, 0.1, "°C", 10),
    ("settle_temp_c10", "settle_temp_rate", "Settle when temperature moves", 0, 5, 0.1, "°C/min", 10),
    ("settle_rh_x10", "settle_rh_rate", "Settle when humidity moves", 0, 5, 0.1, "%/min", 10),
    ("settle_s", "settle_for", "Settle for at most", 0, 30, 0.5, "min", 60),
]
# A rule condition's reading: its name in Home Assistant and how many board
# units make one shown unit (0.1 C, 0.01 kPa...).
RULE_SOURCES = {"temp": ("Temperature (°C)", 10), "rh": ("Humidity (%)", 10), "co2": ("CO2 (ppm)", 1),
                "vpd": ("VPD (kPa)", 100), "temp_rate": ("Temperature change (°C/min)", 10),
                "rh_rate": ("Humidity change (%/min)", 10), "day": ("Light schedule on (1 or 0)", 1),
                "outlet_on": ("Outlet on (1 or 0)", 1), "watts": ("Outlet power (W)", 1),
                "moisture": ("Plant moisture (%)", 1)}
# Each outlet's own settings. Setpoints and band are in its reading's unit
# (°C, % or ppm), so they show with no unit; the board keeps tenths.
OUTLET_NUMBERS = [
    ("day_set", "day_setpoint", "Day setpoint", 10, 5000, 0.1, None, 10),
    ("night_set", "night_setpoint", "Night setpoint", 10, 5000, 0.1, None, 10),
    ("band", "band", "Band", 0.3, 1000, 0.1, None, 10),
    ("fan_on_min", "cycle_on", "Cycle: on for", 1, 60, 1, "min", 1),
    ("fan_off_min", "cycle_off", "Cycle: off for", 0, 60, 1, "min", 1),
    ("fresh_air_min", "fresh_air", "Fresh air each hour", 0, 60, 1, "min", 1),
    ("watts_min", "alarm_below_watts", "Alarm if on and under", 0, 4000, 1, "W", 1),
    ("watts_max", "alarm_above_watts", "Alarm if over", 0, 4000, 1, "W", 1),
    ("max_on_min", "alarm_on_longer", "Alarm if on longer than", 0, 10080, 1, "min", 1),
]
OUTLET_SELECTS = [("role", "role", "Device", ROLES), ("mode", "mode", "Mode", MODES),
                  ("reading", "follows", "Exhaust follows", READINGS)]


def jlist(xs):
    return json.dumps(xs).replace('"', "'")


def areas(w, board, b, sensors, binaries, switches, numbers, selects, buttons):
    topic, cmd_topic = f"harvest/{board}/climate", f"harvest/{board}/cmd"
    av = [{"topic": f"harvest/{board}/avail"}]

    def maker(dev):
        def ent(lst, eid, name, **kw):
            lst.append({"name": name, "unique_id": eid.split(".", 1)[1], "default_entity_id": eid, "device": dev,
                        "availability": av, **kw})

        def reading(eid, name, tpl, **kw):
            ent(sensors, eid, name, state_topic=topic, value_template=tpl, expire_after=30, **kw)

        def flag(eid, name, tpl, **kw):
            ent(binaries, eid, name, state_topic=topic, value_template=tpl, expire_after=30, **kw)
        return ent, reading, flag

    for i, a in enumerate(w["areas"]):
        n = i + 1
        base = f"harvest_{b}_area_{n}"
        aj = f"value_json.areas[{i}]"
        ent, reading, flag = maker({"identifiers": [base], "name": a["name"], "via_device": f"harvest_{b}"})
        reading(f"sensor.{base}_temperature", "Temperature", "{{ %s.air.temp_c }}" % aj, device_class="temperature",
                unit_of_measurement="°C", state_class="measurement")
        reading(f"sensor.{base}_humidity", "Humidity", "{{ %s.air.rh_pct }}" % aj, device_class="humidity",
                unit_of_measurement="%", state_class="measurement")
        if a["air"] == 1:
            reading(f"sensor.{base}_co2", "CO2", "{{ %s.air.co2_ppm }}" % aj, device_class="carbon_dioxide",
                    unit_of_measurement="ppm", state_class="measurement")
        flag(f"binary_sensor.{base}_day", "Lights' day", "{{ 'ON' if %s.day else 'OFF' }}" % aj, icon="mdi:weather-sunny")
        flag(f"binary_sensor.{base}_heat_cut", "Off for heat", "{{ 'ON' if %s.heat_cut else 'OFF' }}" % aj,
             device_class="heat")
        flag(f"binary_sensor.{base}_no_air", "Air sensor problem", "{{ 'OFF' if %s.air.ok else 'ON' }}" % aj,
             device_class="problem")
        reading(f"sensor.{base}_vpd", "VPD", "{{ %s.air.vpd_kpa }}" % aj, unit_of_measurement="kPa",
                device_class="pressure", state_class="measurement")
        reading(f"sensor.{base}_temperature_change", "Temperature change", "{{ %s.air.temp_c_per_min }}" % aj,
                unit_of_measurement="°C/min", state_class="measurement", icon="mdi:thermometer-chevron-up")
        reading(f"sensor.{base}_vpd_humidity_target", "Humidity for the VPD", "{{ %s.vpd_rh_target_pct }}" % aj,
                unit_of_measurement="%", icon="mdi:water-percent")
        flag(f"binary_sensor.{base}_settling", "Settling", "{{ 'ON' if %s.settling else 'OFF' }}" % aj,
             icon="mdi:timer-sand")
        ent(switches, f"switch.{base}_on", "Climate control on", state_topic=topic,
            value_template="{{ 'ON' if %s.on else 'OFF' }}" % aj, command_topic=cmd_topic,
            command_template=cmd('"cmd":"area_set","args":{"area":%d,"key":"on","value":{{ (value == \'ON\') | int }}}' % n))
        ent(switches, f"switch.{base}_vpd_mode", "Humidity follows VPD", state_topic=topic,
            value_template="{{ 'ON' if %s.set.vpd_on else 'OFF' }}" % aj, command_topic=cmd_topic,
            command_template=cmd('"cmd":"area_set","args":{"area":%d,"key":"vpd_on","value":{{ (value == \'ON\') | int }}}' % n))
        for key, suffix, name, lo, hi, step, unit, per in AREA_NUMBERS:
            ent(numbers, f"number.{base}_{suffix}", name, state_topic=topic,
                value_template="{{ (%s.set.%s / %s) | round(2) }}" % (aj, key, per), command_topic=cmd_topic,
                command_template=cmd('"cmd":"area_set","args":{"area":%d,"key":"%s","value":{{ (value | float * %s) | round | int }}}'
                                     % (n, key, per)),
                min=lo, max=hi, step=step, unit_of_measurement=unit, mode="box")
        ent(selects, f"select.{base}_phase", "Phase", state_topic=topic, value_template="{{ %s.phase }}" % aj,
            command_topic=cmd_topic, options=PHASES,
            command_template=cmd('"cmd":"area_set","args":{"area":%d,"key":"phase","value":{{ %s.index(value) }}}'
                                 % (n, jlist(PHASES))))
        for ph in ("veg", "flower"):
            ent(buttons, f"button.{base}_load_{ph}", f"Load {ph} starting values", command_topic=cmd_topic,
                command_template=cmd('"cmd":"area_preset","args":{"area":%d,"phase":"%s"}' % (n, ph)))

    # Each outlet is a device of its own in its area. The board lists the
    # outlets in the wiring's order, so outlet k reads outlets[k].
    for k, o in enumerate(w.get("outlets", [])):
        n = k + 1
        base = f"harvest_{b}_outlet_{n}"
        oj = f"value_json.outlets[{k}]"
        ent, reading, flag = maker({"identifiers": [base], "name": o["name"],
                                    "via_device": f"harvest_{b}_area_{o['area']}"})
        flag(f"binary_sensor.{base}_on", "On", "{{ 'ON' if %s.on else 'OFF' }}" % oj, device_class="power",
             json_attributes_topic=topic,
             json_attributes_template="{{ {'why': %s.why, 'for_s': %s.for_s, 'rule': %s.rule} | tojson }}" % (oj, oj, oj))
        reading(f"sensor.{base}_why", "Why", "{{ %s.why }}" % oj, device_class="enum", options=WHYS,
                entity_category="diagnostic")
        flag(f"binary_sensor.{base}_alarm", "Alarm", "{{ 'ON' if %s.alarms else 'OFF' }}" % oj, device_class="problem",
             json_attributes_topic=topic, json_attributes_template="{{ {'alarms': %s.alarms} | tojson }}" % oj)
        if "plug" in o:
            flag(f"binary_sensor.{base}_plug_problem", "Plug problem",
                 "{{ 'OFF' if %s.reachable and %s.plug_on == %s.on else 'ON' }}" % (oj, oj, oj),
                 device_class="problem")
            reading(f"sensor.{base}_power", "Power", "{{ %s.watts }}" % oj, device_class="power",
                    unit_of_measurement="W", state_class="measurement")
        for key, suffix, name, options in OUTLET_SELECTS:
            ent(selects, f"select.{base}_{suffix}", name, state_topic=topic,
                value_template="{{ %s.%s }}" % (oj, key if key != "reading" else "set.reading"),
                command_topic=cmd_topic, options=options,
                command_template=cmd('"cmd":"outlet_set","args":{"outlet":%d,"key":"%s","value":"{{ value }}"}'
                                     % (n, key)))
        ent(selects, f"select.{base}_fan_mode", "Fan runs", state_topic=topic,
            value_template="{{ %s[%s.set.fan_mode] }}" % (jlist(FAN_MODES), oj), command_topic=cmd_topic,
            options=FAN_MODES,
            command_template=cmd('"cmd":"outlet_set","args":{"outlet":%d,"key":"fan_mode","value":"{{ value }}"}' % n))
        for key, suffix, name, lo, hi, step, unit, per in OUTLET_NUMBERS:
            kw = {"unit_of_measurement": unit} if unit else {}
            ent(numbers, f"number.{base}_{suffix}", name, state_topic=topic,
                value_template="{{ (%s.set.%s / %s) | round(2) }}" % (oj, key, per), command_topic=cmd_topic,
                command_template=cmd('"cmd":"outlet_set","args":{"outlet":%d,"key":"%s","value":{{ (value | float * %s) | round | int }}}'
                                     % (n, key, per)),
                min=lo, max=hi, step=step, mode="box", **kw)


def rules(w, board, b, sensors, scripts):
    """Rules are set with a script (Home Assistant has no form for a list of
    conditions) and listed by a sensor whose attributes the dashboard shows."""
    topic, cmd_topic = f"harvest/{board}/climate", f"harvest/{board}/cmd"
    sensors.append({"name": "Climate rules", "unique_id": f"harvest_{b}_rules",
                    "default_entity_id": f"sensor.harvest_{b}_rules", "device": {"identifiers": [f"harvest_{b}"]},
                    "availability": [{"topic": f"harvest/{board}/avail"}], "state_topic": topic,
                    "value_template": "{{ value_json.rules | length }}", "icon": "mdi:source-branch",
                    "json_attributes_topic": topic,
                    "json_attributes_template": "{{ {'rules': value_json.rules, "
                                                "'outlets': value_json.outlets | map(attribute='name') | list, "
                                                "'areas': value_json.areas | map(attribute='name') | list} | tojson }}"})
    outlets = [{"label": f"{k + 1}: {o['name']}", "value": str(k + 1)} for k, o in enumerate(w.get("outlets", []))]
    sources = [{"label": name, "value": key} for key, (name, _) in RULE_SOURCES.items()]
    scale = "{" + ", ".join(f"'{k}': {per}" for k, (_, per) in RULE_SOURCES.items()) + "}"
    fields = {
        "rule": {"name": "Rule number", "description": "Its place in the list: an earlier rule wins. One past the last adds it.",
                 "required": True, "default": 1, "selector": {"number": {"min": 1, "max": 32, "mode": "box"}}},
        "on": {"name": "On", "default": True, "selector": {"boolean": {}}},
        "outlet": {"name": "Outlet it drives", "required": True, "default": "1",
                   "selector": {"select": {"options": outlets or [{"label": "1", "value": "1"}]}}},
        "action": {"name": "Then", "required": True, "default": "on",
                   "selector": {"select": {"options": [{"label": "Turn it on", "value": "on"},
                                                       {"label": "Hold it off", "value": "off"}]}}},
        "hold": {"name": "Keep it at least (s)", "default": 0,
                 "selector": {"number": {"min": 0, "max": 3600, "mode": "box"}}},
    }
    for c in (1, 2, 3):
        fields[f"src{c}"] = {"name": f"Condition {c}: reading", "required": c == 1, "default": "temp" if c == 1 else "none",
                             "selector": {"select": {"options": ([] if c == 1 else [{"label": "None", "value": "none"}])
                                                     + sources}}}
        fields[f"of{c}"] = {"name": f"Condition {c}: area, outlet or plant number", "default": 1,
                            "selector": {"number": {"min": 1, "max": 32, "mode": "box"}}}
        fields[f"op{c}"] = {"name": f"Condition {c}: when it is", "default": "above",
                            "selector": {"select": {"options": [{"label": "At or above", "value": "above"},
                                                                {"label": "At or below", "value": "below"},
                                                                {"label": "Exactly (1 or 0)", "value": "is"}]}}}
        fields[f"value{c}"] = {"name": f"Condition {c}: value", "default": 25,
                               "selector": {"number": {"min": -50, "max": 40000, "step": 0.01, "mode": "box"}}}
        fields[f"band{c}"] = {"name": f"Condition {c}: lets go once back past it by", "default": 0.5,
                              "selector": {"number": {"min": 0, "max": 1000, "step": 0.01, "mode": "box"}}}
    conds = ", ".join(f"[src{c} | default('none'), of{c} | default(1), op{c} | default('above'), "
                      f"value{c} | default(0), band{c} | default(0)]" for c in (1, 2, 3))
    payload = cmd('"cmd":"rule_set","args":'
                  "{% set scale = " + scale + " %}{% set ns = namespace(when=[]) %}"
                  "{% for c in [" + conds + "] %}{% if c[0] in scale %}"
                  "{% set ns.when = ns.when + [{'src': c[0], 'of': c[1] | int, 'op': c[2], "
                  "'value': (c[3] | float * scale[c[0]]) | round | int, "
                  "'band': 0 if c[2] == 'is' else (c[4] | float * scale[c[0]]) | round | int}] %}"
                  "{% endif %}{% endfor %}"
                  "{{ {'rule': rule | int, 'on': on | default(true) | bool, 'outlet': outlet | int, 'action': action, "
                  "'hold_s': hold | default(0) | int, 'when': ns.when} | tojson }}")
    scripts[f"harvest_{b}_set_rule"] = {
        "alias": f"Set a Harvest {board} climate rule",
        "description": "Turn an outlet on, or hold it off, while every condition holds. The board's safety rules and "
                       "outlets set on or off by hand still come first. Values in the reading's own unit.",
        "icon": "mdi:source-branch-plus",
        "fields": fields,
        "sequence": [{"action": "mqtt.publish", "data": {"topic": cmd_topic, "payload": payload}}],
    }
    scripts[f"harvest_{b}_remove_rule"] = {
        "alias": f"Remove a Harvest {board} climate rule",
        "icon": "mdi:source-branch-remove",
        "fields": {"rule": {"name": "Rule number", "required": True, "default": 1,
                            "selector": {"number": {"min": 1, "max": 32, "mode": "box"}}}},
        "sequence": [{"action": "mqtt.publish", "data": {
            "topic": cmd_topic, "payload": cmd('"cmd":"rule_clear","args":{"rule":{{ rule | int }}}')}}],
    }


def rules_card(b):
    """The rules in words, from the board's own report."""
    names = json.dumps({k: name for k, (name, _) in RULE_SOURCES.items()})
    scale = "{" + ", ".join(f"'{k}': {per}" for k, (_, per) in RULE_SOURCES.items()) + "}"
    content = (
        "{% set r = state_attr('sensor.harvest_" + b + "_rules', 'rules') or [] %}"
        "{% set outs = state_attr('sensor.harvest_" + b + "_rules', 'outlets') or [] %}"
        "{% set areas = state_attr('sensor.harvest_" + b + "_rules', 'areas') or [] %}"
        "{% set names = " + names + " %}{% set scale = " + scale + " %}"
        "{% if not r %}No rules yet. Add one with the Set a climate rule script.{% endif %}"
        "{% for x in r %}"
        "{{ x.n }}. {{ 'Turn on' if x.action == 'on' else 'Hold off' }} "
        "**{{ outs[x.outlet - 1] if x.outlet <= outs | length else 'outlet ' ~ x.outlet }}** when "
        "{% for c in x.when %}{{ ' and ' if not loop.first }}"
        "{% if c.src in ['outlet_on', 'watts'] %}{{ outs[c.of - 1] if c.of <= outs | length else 'outlet ' ~ c.of }}"
        "{% elif c.src == 'moisture' %}plant {{ c.of }}"
        "{% else %}{{ areas[c.of - 1] if c.of <= areas | length else 'area ' ~ c.of }}{% endif %} "
        "{{ names[c.src].split(' (')[0] | lower }} {{ {'above': 'at or above', 'below': 'at or below', 'is': 'is'}[c.op] }} "
        "{{ c.value if scale[c.src] == 1 else c.value / scale[c.src] }}{% endfor %}"
        "{{ ', kept ' ~ x.hold_s ~ ' s' if x.hold_s }}"
        "{{ ' (off)' if not x.on }}{{ ', applies now' if x.applies and x.on }}\n"
        "{% endfor %}")
    return {"type": "vertical-stack", "cards": [
        {"type": "markdown", "title": "Climate rules", "content": content},
        {"type": "entities", "entities": [
            {"entity": f"script.harvest_{b}_set_rule", "name": "Set a climate rule"},
            {"entity": f"script.harvest_{b}_remove_rule", "name": "Remove a climate rule"}]}]}


def area_cards(w, b):
    cards = []
    for i, a in enumerate(w["areas"]):
        base = f"harvest_{b}_area_{i + 1}"
        mine = [(k + 1, o) for k, o in enumerate(w.get("outlets", [])) if o["area"] == i + 1]
        stack = [
            {"type": "entities", "title": a["name"], "state_color": True, "entities": [
                f"sensor.{base}_temperature", f"sensor.{base}_humidity",
                *([f"sensor.{base}_co2"] if a["air"] == 1 else []),
                f"sensor.{base}_vpd", f"sensor.{base}_temperature_change", f"binary_sensor.{base}_day",
                f"binary_sensor.{base}_heat_cut", f"binary_sensor.{base}_no_air", f"binary_sensor.{base}_settling",
                *[x for n, o in mine for x in (
                    [{"entity": f"binary_sensor.harvest_{b}_outlet_{n}_on", "name": o["name"]},
                     {"entity": f"binary_sensor.harvest_{b}_outlet_{n}_alarm", "name": f"{o['name']} alarm"}] +
                    ([{"entity": f"sensor.harvest_{b}_outlet_{n}_power", "name": f"{o['name']} power"},
                      {"entity": f"binary_sensor.harvest_{b}_outlet_{n}_plug_problem",
                       "name": f"{o['name']} plug problem"}] if "plug" in o else []))]]},
            {"type": "entities", "title": f"{a['name']} settings", "entities": [
                f"switch.{base}_on", f"select.{base}_phase", f"switch.{base}_vpd_mode",
                f"sensor.{base}_vpd_humidity_target",
                *[f"number.{base}_{suffix}" for _, suffix, *_ in AREA_NUMBERS],
                f"button.{base}_load_veg", f"button.{base}_load_flower"]},
        ]
        for n, o in mine:
            ob = f"harvest_{b}_outlet_{n}"
            stack.append({"type": "entities", "title": o["name"], "state_color": True, "entities": [
                f"select.{ob}_role", f"select.{ob}_mode", f"select.{ob}_follows", f"select.{ob}_fan_mode",
                *[f"number.{ob}_{suffix}" for _, suffix, *_ in OUTLET_NUMBERS], f"sensor.{ob}_why"]})
        stack.append({"type": "history-graph", "hours_to_show": 48, "entities": [
            f"sensor.{base}_temperature", f"sensor.{base}_humidity",
            *[f"binary_sensor.harvest_{b}_outlet_{n}_on" for n, _ in mine]]})
        cards.append({"type": "vertical-stack", "cards": stack})
    cards.append(rules_card(b))
    return cards


def plant_names(w, wirings):
    """For each (node index, probe index) of a gateway, the name it goes by:
    the plant it sits in, from a controller's wiring with the same node MAC,
    or the node's own name and probe number."""
    names = {}
    for n, node in enumerate(w["nodes"]):
        for k in range(len(node["probes"])):
            names[(n, k)] = f"{node['name']} probe {k + 1}"
        for c in wirings:
            for cn in c.get("nodes", []):
                if cn["mac"].lower() != node["mac"].lower():
                    continue
                for k, sensor in enumerate(node["probes"]):
                    for z in c["zones"]:
                        if sensor is not None and sensor in z["sensors"]:
                            names[(n, k)] = f"{z['name']} probe {z['sensors'].index(sensor) + 1}"
    return names


def build_gateway(w, wirings=()):
    """A sensor gateway: readings only. It takes no commands, so the package
    sends nothing."""
    board = w["board"]
    b = slug(board)
    topic, avail = f"harvest/{board}/readings", f"harvest/{board}/avail"
    dev = {"identifiers": [f"harvest_{b}"], "name": f"Harvest {board}", "model": "ESP32-C6 sensor gateway"}
    av = [{"topic": avail}]
    sensors, binaries = [], []
    names = plant_names(w, wirings)

    def ent(lst, eid, name, **kw):
        # Readings come at least every 30 s; three missed and they show as unknown.
        lst.append({"name": name, "unique_id": eid.split(".", 1)[1], "default_entity_id": eid, "device": dev,
                    "availability": av, "state_topic": topic, "expire_after": 90, **kw})

    ent(sensors, f"sensor.harvest_{b}_unpaired_node_messages", "Messages from unpaired nodes",
        value_template="{{ value_json.unpaired_node_msgs }}", state_class="measurement", entity_category="diagnostic")
    for n, node in enumerate(w["nodes"]):
        base = f"harvest_{b}_node_{n + 1}"
        nd = f"value_json.nodes[{n}]"
        ent(sensors, f"sensor.{base}_battery", f"{node['name']} node battery",
            value_template="{{ (%s.battery_mv / 1000) | round(2) if %s.battery_mv is not none else None }}" % (nd, nd),
            device_class="voltage", unit_of_measurement="V", state_class="measurement")
        ent(sensors, f"sensor.{base}_battery_level", f"{node['name']} node battery level",
            value_template="{{ %s.battery }}" % nd, device_class="enum", options=["ok", "low", "critical"])
        ent(sensors, f"sensor.{base}_last_report", f"{node['name']} node last report",
            value_template="{{ %s.age_s }}" % nd, device_class="duration", unit_of_measurement="s",
            entity_category="diagnostic")
        ent(sensors, f"sensor.{base}_temperature", f"{node['name']} mix temperature",
            value_template="{{ %s.temp_c }}" % nd, device_class="temperature", unit_of_measurement="°C",
            state_class="measurement")
        for k in range(len(node["probes"])):
            pr = f"{nd}.probes[{k}]"
            label = names[(n, k)]
            ent(sensors, f"sensor.{base}_probe_{k + 1}_raw", f"{label} raw",
                value_template="{{ %s.raw }}" % pr, state_class="measurement", icon="mdi:water-percent",
                json_attributes_topic=topic,
                json_attributes_template="{{ {'sensor': %s.sensor, 'ok': %s.ok, 'age_s': %s.age_s} | tojson }}" % (pr, pr, nd))
            ent(binaries, f"binary_sensor.{base}_probe_{k + 1}_problem", f"{label} problem",
                value_template="{{ 'OFF' if %s.ok else 'ON' }}" % pr, device_class="problem")

    package = {"mqtt": {"sensor": sensors, "binary_sensor": binaries}}
    cards = []
    for n, node in enumerate(w["nodes"]):
        base = f"harvest_{b}_node_{n + 1}"
        raws = [f"sensor.{base}_probe_{k + 1}_raw" for k in range(len(node["probes"]))]
        cards.append({"type": "vertical-stack", "cards": [
            {"type": "entities", "title": f"{node['name']} node", "state_color": True, "entities": [
                f"sensor.{base}_battery", f"sensor.{base}_battery_level", f"sensor.{base}_last_report",
                f"sensor.{base}_temperature", *raws,
                *[f"binary_sensor.{base}_probe_{k + 1}_problem" for k in range(len(node["probes"]))]]},
            {"type": "history-graph", "hours_to_show": 72, "entities": raws},
        ]})
    cards.append({"type": "entities", "title": f"Harvest {board}", "entities": [
        f"sensor.harvest_{b}_unpaired_node_messages"]})
    dashboard = {"title": f"Harvest {board} sensors", "views": [{"title": "Sensors", "path": "sensors", "cards": cards}]}
    return package, dashboard


HEADER = "# Written by ark/homeassistant/make_package.py from wiring/{name}.json. Don't edit by hand: change\n# the wiring and run it again.\n"


def render(wiring_path):
    w = json.loads(Path(wiring_path).read_text())
    if "zones" in w:
        package, dashboard = build(w)
    else:
        others = [json.loads(p.read_text()) for p in sorted((HERE / "wiring").glob("*.json"))]
        package, dashboard = build_gateway(w, [o for o in others if "zones" in o])
    name = w["board"]
    dump = lambda d: yaml.safe_dump(d, sort_keys=False, allow_unicode=True, width=1000)
    return {
        HERE / "packages" / f"harvest_{slug(name)}.yaml": HEADER.format(name=name) + dump(package),
        HERE / "dashboards" / f"harvest_{slug(name)}.yaml": HEADER.format(name=name) + dump(dashboard),
    }


def main(argv):
    for path in argv[1:] or sorted(str(p) for p in (HERE / "wiring").glob("*.json")):
        for out, text in render(path).items():
            out.write_text(text)
            print(f"wrote {out.relative_to(HERE.parent.parent)}")


if __name__ == "__main__":
    main(sys.argv)
