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

    package = {"mqtt": {"sensor": sensors, "binary_sensor": binaries, "switch": switches, "number": numbers,
                        "button": buttons},
               "script": scripts, "automation": automations}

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
            {"type": "history-graph", "hours_to_show": 72, "entities": [
                f"sensor.{base}_moisture", f"number.{base}_water_below"]},
        ]})
    cards.append({"type": "entities", "title": "Probes and sensor nodes", "entities": [
        *[f"sensor.harvest_{b}_probe_{k + 1}" for k in range(len(w["sensors"]))],
        *[x for n in range(len(w.get("nodes", []))) for x in (
            f"sensor.harvest_{b}_node_{n + 1}_battery", f"sensor.harvest_{b}_node_{n + 1}_battery_level",
            f"sensor.harvest_{b}_node_{n + 1}_last_report")],
        f"script.harvest_{b}_calibrate"]})
    dashboard = {"title": f"Harvest {board}", "views": [{"title": "Garden", "path": "garden", "cards": cards}]}
    return package, dashboard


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
