"""The Home Assistant packages and dashboards, against the firmware's real
status (garden controllers) or readings (sensor gateways) for the same
wiring, and against the command contract."""
import json
import re

import pytest

import helpers as h

import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location("make_package", h.HA / "make_package.py")
mp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mp)

WIRINGS = sorted((h.HA / "wiring").glob("*.json"))
CONTROLLERS = [w for w in WIRINGS if "zones" in json.loads(w.read_text())]
GATEWAYS = [w for w in WIRINGS if "zones" not in json.loads(w.read_text())]
CMD = h.validator("cmd")


def packages(wirings=None):
    out = []
    for w in CONTROLLERS if wirings is None else wirings:
        wiring = json.loads(w.read_text())
        pkg = h.load_yaml(h.HA / "packages" / f"harvest_{mp.slug(wiring['board'])}.yaml")
        dash = h.load_yaml(h.HA / "dashboards" / f"harvest_{mp.slug(wiring['board'])}.yaml")
        out.append((wiring, pkg, dash))
    return out


def entities(pkg):
    for platform, items in pkg["mqtt"].items():
        for e in items:
            yield platform, e


def made_by(pkg):
    """Every entity id the package makes: MQTT entities, scripts and helpers."""
    out = {e["default_entity_id"] for _, e in entities(pkg)} | {f"script.{s}" for s in pkg["script"]}
    for domain in ("input_number", "input_datetime", "input_text", "input_boolean"):
        out |= {f"{domain}.{k}" for k in pkg.get(domain, {})}
    return out


def statuses(board):
    found = [(n, m) for n, m in h.firmware_payloads("harvest.status__ark_") if m["board"] == board]
    assert len(found) >= 3, "the firmware writes several statuses for each Ark wiring"
    return found


def test_committed_files_match_the_wiring():
    for w in WIRINGS:
        for path, text in mp.render(w).items():
            assert path.read_text() == text, f"{path.name} is out of date: run make_package.py"


def test_every_entity_has_a_unique_id_and_entity_id_of_its_own_kind():
    ids, eids = set(), set()   # across every board and gateway: they share one Home Assistant
    for wiring, pkg, _ in packages(WIRINGS):
        for platform, e in entities(pkg):
            assert e["unique_id"] not in ids
            assert e["default_entity_id"] not in eids
            assert e["default_entity_id"].startswith(platform + ".")
            ids.add(e["unique_id"])
            eids.add(e["default_entity_id"])


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_every_reading_renders_for_the_boards_real_status(wiring, pkg, dash):
    hass = h.Hass()
    for name, msg in statuses(wiring["board"]):
        assert h.validator("harvest.status").is_valid(msg)
        for platform, e in entities(pkg):
            if e.get("state_topic") != f"harvest/{wiring['board']}/status":
                continue
            for key in ("value_template", "json_attributes_template"):
                if key not in e:
                    continue
                out = hass.render(e[key], value=json.dumps(msg), value_json=msg)
                if key == "json_attributes_template":
                    json.loads(out)
                elif platform in ("binary_sensor", "switch"):
                    assert out in ("ON", "OFF"), (e["default_entity_id"], name, out)
                elif e.get("device_class") == "enum":
                    assert out in e["options"] or out == "None", (e["default_entity_id"], name, out)
                else:
                    assert out == "None" or re.fullmatch(r"-?\d+(\.\d+)?", out), (e["default_entity_id"], name, out)


def test_a_null_reading_shows_as_unknown_never_as_zero():
    hass = h.Hass()
    wiring, pkg, _ = packages()[0]
    msg = dict(statuses(wiring["board"]))["harvest.status__ark_home_1_nothing_heard.json"]
    for platform, e in entities(pkg):
        if e["default_entity_id"].endswith(("_moisture", "_co2", "_probe_1", "_air_temperature", "_battery")):
            assert hass.render(e["value_template"], value_json=msg) == "None", e["default_entity_id"]


def test_an_unreadable_float_shows_as_low():
    hass = h.Hass()
    wiring, pkg, _ = packages()[0]
    msg = dict(statuses(wiring["board"]))["harvest.status__ark_home_1_nothing_heard.json"]
    assert msg["reservoirs"][0]["low"] is None
    e = next(e for _, e in entities(pkg) if e["default_entity_id"].endswith("_reservoir_1_low"))
    assert hass.render(e["value_template"], value_json=msg) == "ON"


def rendered_commands(wiring, pkg):
    """Every command the package can send, rendered with the inputs it can get."""
    hass = h.Hass()
    out = []
    for platform, e in entities(pkg):
        if "command_template" not in e:
            continue
        if platform == "switch":
            values = ["ON", "OFF"]
        elif platform == "number":
            values = [e["min"], e["max"], float(e["min"] + e["max"]) / 2]
        elif platform == "select":
            values = e["options"]
        else:
            values = [None]
        for v in values:
            out.append((e["default_entity_id"], e["command_topic"], hass.render(e["command_template"], value=v)))
    for sid, script in pkg["script"].items():
        steps = [st for st in script["sequence"] if st["action"] == "mqtt.publish"]
        if not steps:
            continue                      # a script that only fills in helpers sends nothing to the board
        fields = {k: (f.get("default") or f["selector"]["number"]["max"]) for k, f in script["fields"].items()}
        for step in steps:
            out.append((f"script.{sid}", step["data"]["topic"], hass.render(step["data"]["payload"], **fields)))
    return out


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_every_command_is_one_the_board_accepts(wiring, pkg, dash):
    cmds = rendered_commands(wiring, pkg)
    assert len(cmds) > 4 * len(wiring["zones"])
    for who, topic, payload in cmds:
        assert topic == f"harvest/{wiring['board']}/cmd", who
        msg = json.loads(payload)
        errors = [e.message for e in CMD.iter_errors(msg)]
        assert not errors, (who, payload, errors)
        args = msg.get("args", {})
        if isinstance(args.get("zone"), int):
            assert 1 <= args["zone"] <= len(wiring["zones"]), who
        if "sensor" in args:
            assert 1 <= args["sensor"] <= len(wiring["sensors"]), who


def test_switches_send_what_they_say():
    wiring, pkg, _ = packages()[0]
    hass = h.Hass()
    sw = next(e for p, e in entities(pkg) if p == "switch" and e["default_entity_id"].endswith("zone_2_on"))
    on = json.loads(hass.render(sw["command_template"], value="ON"))
    off = json.loads(hass.render(sw["command_template"], value="OFF"))
    assert on["args"] == {"zone": 2, "key": "on", "value": 1}
    assert off["args"] == {"zone": 2, "key": "on", "value": 0}


def test_wiring_can_only_be_changed_at_the_board():
    """Nothing in Home Assistant can send a wiring key or a command the
    contract doesn't list."""
    for wiring, pkg, _ in packages():
        for who, topic, payload in rendered_commands(wiring, pkg):
            msg = json.loads(payload)
            assert msg["cmd"] in ("water_now", "set", "set_name", "calibrate", "clear_lock", "stop", "resume",
                                  "area_set", "area_preset")
            if msg["cmd"] == "set":
                assert msg["args"]["key"] not in ("pump", "valve", "reservoir", "sensors")


def test_the_dashboard_only_shows_entities_the_package_makes():
    for wiring, pkg, dash in packages():
        made = made_by(pkg)
        used = set()

        def walk(node):
            if isinstance(node, dict):
                for k, v in node.items():
                    if k == "entity" and isinstance(v, str):
                        used.add(v)
                    walk(v)
            elif isinstance(node, list):
                for v in node:
                    if isinstance(v, str) and "." in v:
                        used.add(v)
                    walk(v)
        walk(dash)
        assert used and used <= made, used - made
        zones_shown = [c for c in dash["views"][0]["cards"] if c["type"] == "vertical-stack"]
        assert len(zones_shown) == len(wiring["zones"])


def test_a_refused_command_becomes_a_notification():
    wiring, pkg, _ = packages()[0]
    auto = pkg["automation"][0]
    assert auto["triggers"][0]["topic"] == f"harvest/{wiring['board']}/reply"
    hass = h.Hass()
    cond = auto["conditions"][0]["value_template"]
    for name, reply in h.examples("valid", "reply"):
        shown = hass.render(cond, trigger={"payload_json": reply}) == "True"
        assert shown == (reply["ok"] is False), name


def board_limit(name):
    text = (h.ROOT / "firmware/controller/components/harvest_logic/include/hv_limits.h").read_text()
    return int(re.search(r"#define\s+%s\s+(\d+)" % name, text).group(1))


def test_dose_controls_stay_inside_the_boards_limits():
    """The board refuses a dose past its cap, so a control that offers more
    would only ever get refused. Keep them the same."""
    lo, hi = board_limit("HV_DOSE_S_MIN"), board_limit("HV_DOSE_S_MAX")
    for wiring, pkg, _ in packages():
        doses = [e for p, e in entities(pkg) if p == "number" and e["default_entity_id"].endswith("_dose")]
        assert len(doses) == len(wiring["zones"])
        for e in doses:
            assert (e["min"], e["max"]) == (lo, hi), e["default_entity_id"]
        for sid, script in pkg["script"].items():
            if "seconds" in script["fields"]:
                sel = script["fields"]["seconds"]["selector"]["number"]
                assert (sel["min"], sel["max"]) == (lo, hi), sid


# ---- sensor gateways ----

def readings(board):
    found = [(n, m) for n, m in h.firmware_payloads("harvest.readings__ark_") if m["board"] == board]
    assert len(found) >= 3, "the gateway firmware writes several readings for each Ark gateway wiring"
    return found


def test_there_is_a_gateway_wiring_and_it_names_a_node_a_controller_has():
    assert GATEWAYS
    macs = {n["mac"].lower() for w in CONTROLLERS for n in json.loads(w.read_text())["nodes"]}
    for w in GATEWAYS:
        assert {n["mac"].lower() for n in json.loads(w.read_text())["nodes"]} <= macs


@pytest.mark.parametrize("wiring,pkg,dash", packages(GATEWAYS))
def test_every_gateway_reading_renders_for_its_real_readings(wiring, pkg, dash):
    hass = h.Hass()
    for name, msg in readings(wiring["board"]):
        assert h.validator("harvest.readings").is_valid(msg)
        for platform, e in entities(pkg):
            assert e["state_topic"] == f"harvest/{wiring['board']}/readings"
            out = hass.render(e["value_template"], value=json.dumps(msg), value_json=msg)
            if "json_attributes_template" in e:
                json.loads(hass.render(e["json_attributes_template"], value_json=msg))
            if platform == "binary_sensor":
                assert out in ("ON", "OFF"), (e["default_entity_id"], name, out)
            elif e.get("device_class") == "enum":
                assert out in e["options"] or out == "None", (e["default_entity_id"], name, out)
            else:
                assert out == "None" or re.fullmatch(r"-?\d+(\.\d+)?", out), (e["default_entity_id"], name, out)


@pytest.mark.parametrize("wiring,pkg,dash", packages(GATEWAYS))
def test_a_node_the_gateway_hasnt_heard_shows_unknown_and_a_problem_never_zero(wiring, pkg, dash):
    hass = h.Hass()
    msg = dict(readings(wiring["board"]))["harvest.readings__ark_home_gw_nothing_heard.json"]
    for platform, e in entities(pkg):
        eid = e["default_entity_id"]
        out = hass.render(e["value_template"], value_json=msg)
        if eid.endswith(("_raw", "_battery", "_temperature", "_last_report", "_battery_level")):
            assert out == "None", eid
        if eid.endswith("_problem"):
            assert out == "ON", eid


@pytest.mark.parametrize("wiring,pkg,dash", packages(GATEWAYS))
def test_a_flagged_or_stale_probe_shows_as_a_problem_with_its_reading(wiring, pkg, dash):
    hass = h.Hass()
    got = dict(readings(wiring["board"]))
    heard, quiet = got["harvest.readings__ark_home_gw_heard.json"], got["harvest.readings__ark_home_gw_quiet.json"]
    ok = [p["ok"] for p in heard["nodes"][0]["probes"]]
    assert True in ok and False in ok, "the firmware's readings have a working and a flagged probe"
    for k, p in enumerate(heard["nodes"][0]["probes"]):
        e = next(e for _, e in entities(pkg) if e["default_entity_id"].endswith(f"_node_1_probe_{k + 1}_problem"))
        assert hass.render(e["value_template"], value_json=heard) == ("OFF" if p["ok"] else "ON")
        assert hass.render(e["value_template"], value_json=quiet) == "ON"      # older than 15 minutes
        raw = next(e for _, e in entities(pkg) if e["default_entity_id"].endswith(f"_node_1_probe_{k + 1}_raw"))
        assert hass.render(raw["value_template"], value_json=heard) == str(p["raw"])


@pytest.mark.parametrize("wiring,pkg,dash", packages(GATEWAYS))
def test_a_gateway_package_sends_nothing(wiring, pkg, dash):
    """The gateway takes no commands, so nothing in its package publishes."""
    text = json.dumps(pkg)
    assert "command_topic" not in text and "mqtt.publish" not in text
    assert set(pkg) == {"mqtt"} and set(pkg["mqtt"]) <= {"sensor", "binary_sensor"}


def test_gateway_probes_are_named_after_the_plants_they_sit_in():
    wiring, pkg, _ = packages(GATEWAYS)[0]
    controller = next(json.loads(w.read_text()) for w in CONTROLLERS)
    names = {e["default_entity_id"]: e["name"] for _, e in entities(pkg)}
    for k, sensor in enumerate(wiring["nodes"][0]["probes"]):
        zone = next(z for z in controller["zones"] if sensor in z["sensors"])
        want = f"{zone['name']} probe {zone['sensors'].index(sensor) + 1} raw"
        assert names[f"sensor.harvest_home_gw_node_1_probe_{k + 1}_raw"] == want
    # A node no controller has keeps its own name.
    alone = dict(wiring, nodes=[dict(wiring["nodes"][0], mac="40:4c:ca:aa:bb:cc")])
    pkg2, _ = mp.build_gateway(alone, [controller])
    assert pkg2["mqtt"]["sensor"][5]["name"] == "Bench probe 1 raw"


def test_the_gateway_dashboard_only_shows_entities_its_package_makes():
    for wiring, pkg, dash in packages(GATEWAYS):
        made = {e["default_entity_id"] for _, e in entities(pkg)}
        used = set()

        def walk(node):
            if isinstance(node, dict):
                for v in node.values():
                    walk(v)
            elif isinstance(node, list):
                for v in node:
                    if isinstance(v, str) and "." in v:
                        used.add(v)
                    walk(v)
        walk(dash)
        assert used and used <= made, used - made
