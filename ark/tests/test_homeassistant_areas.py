"""Home Assistant's side of grow areas and plants: each area's readings and
settings against the board's real climate report, every area control sends
a command the board takes and nothing past its hard limits, and the plant
and reservoir forms send Ark exactly what the contract says."""
import datetime as dt
import json
import re

import jinja2
import pytest

import helpers as h
from test_homeassistant import CMD, entities, made_by, mp, packages, rendered_commands


def area_wiring():
    path = h.PAYLOADS / "wiring__two_areas.txt"
    if not path.exists():
        raise RuntimeError("run make -C firmware/controller test first")
    return json.loads(path.read_text())


@pytest.fixture(scope="module")
def area_pkg():
    w = area_wiring()
    pkg, dash = mp.build(w)
    return w, pkg, dash


def climates():
    return [(n, m) for n, m in h.firmware_payloads("harvest.climate__") if m["areas"]]


class Hass(h.Hass):
    """Adds what the plant and reservoir templates use: states(),
    state_attr(), is_state(), float with a default, regex_replace, truncate,
    timestamp_custom."""

    def __init__(self, states=None, attrs=None, now=dt.datetime(2026, 12, 30, 18, 0, tzinfo=dt.timezone.utc)):
        super().__init__(now=now)
        states, attrs = states or {}, attrs or {}
        self.env.globals["states"] = lambda e: states.get(e, "unknown")
        self.env.globals["state_attr"] = lambda e, a: attrs.get((e, a))
        self.env.globals["is_state"] = lambda e, v: states.get(e) == v

        def flt(v, default=None):
            try:
                return float(v)
            except (TypeError, ValueError):
                if default is None:
                    raise
                return default
        self.env.filters["float"] = flt
        self.env.filters["int"] = lambda v, default=0: int(float(v)) if v is not None else default
        self.env.filters["regex_replace"] = lambda v, find, rep: re.sub(find, rep, v)
        self.env.filters["timestamp_custom"] = lambda v, fmt, local=True: dt.datetime.fromtimestamp(
            v, dt.timezone.utc).strftime(fmt)


# ---- areas ----

def test_the_area_wiring_has_both_kinds_of_switching(area_pkg):
    w, pkg, dash = area_pkg
    assert len(w["areas"]) == 2
    kinds = {k for a in w["areas"] for d in a["devices"].values() for k in d}
    assert kinds == {"plug", "out"}


def test_every_area_reading_renders_for_the_boards_real_climate(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    topic = f"harvest/{w['board']}/climate"
    area_entities = [(p, e) for p, e in entities(pkg) if e.get("state_topic") == topic]
    assert len(area_entities) > 40
    for name, msg in climates():
        assert msg["board"] == w["board"]
        for platform, e in area_entities:
            out = hass.render(e["value_template"], value_json=msg)
            if "json_attributes_template" in e:
                json.loads(hass.render(e["json_attributes_template"], value_json=msg))
            if platform in ("binary_sensor", "switch"):
                assert out in ("ON", "OFF"), (e["default_entity_id"], name, out)
            elif platform == "select" or e.get("device_class") == "enum":
                assert out in e["options"], (e["default_entity_id"], name, out)
            else:
                assert out == "None" or re.fullmatch(r"-?\d+(\.\d+)?", out), (e["default_entity_id"], name, out)


def test_each_area_entity_reads_its_own_area_and_device(area_pkg):
    """The package finds a device by its place in the board's list; a wrong
    place would show the heater's state as the light's."""
    w, pkg, _ = area_pkg
    hass = h.Hass()
    name, msg = climates()[0]
    for i, a in enumerate(msg["areas"]):
        for d in a["devices"]:
            e = next(e for _, e in entities(pkg)
                     if e["default_entity_id"] == f"sensor.harvest_{mp.slug(w['board'])}_area_{i + 1}_{d['dev']}_why")
            assert hass.render(e["value_template"], value_json=msg) == d["why"]
        t = next(e for _, e in entities(pkg)
                 if e["default_entity_id"] == f"number.harvest_{mp.slug(w['board'])}_area_{i + 1}_day_temp")
        assert float(hass.render(t["value_template"], value_json=msg)) == a["set"]["day_temp_c10"] / 10


def test_a_lost_air_sensor_shows_a_problem_and_unknown_never_zero(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    msg = dict(climates())["harvest.climate__no_clock_no_air_plug_unreachable.json"]
    b = mp.slug(w["board"])
    assert msg["areas"][1]["air"]["ok"] is False
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    assert hass.render(get[f"binary_sensor.harvest_{b}_area_2_no_air"]["value_template"], value_json=msg) == "ON"
    assert hass.render(get[f"sensor.harvest_{b}_area_2_temperature"]["value_template"], value_json=msg) == "None"
    unreachable = [d["dev"] for d in msg["areas"][1]["devices"] if "plug" in d and not d["reachable"]]
    assert unreachable
    for d in unreachable:
        assert hass.render(get[f"binary_sensor.harvest_{b}_area_2_{d}_plug_problem"]["value_template"],
                           value_json=msg) == "ON"


def board_hard_limits():
    """The climate schema's settings ranges, which mirror hv_limits.h."""
    return {k: (v["minimum"], v["maximum"]) for k, v in
            h.schema("harvest.climate")["properties"]["areas"]["items"]["properties"]["set"]["properties"].items()}


def test_every_area_control_sends_a_command_the_board_takes_within_its_limits(area_pkg):
    w, pkg, _ = area_pkg
    limits = board_hard_limits()
    cmds = [c for c in rendered_commands(w, pkg) if '"area_' in c[2]]
    assert len(cmds) > 2 * (len(mp.AREA_NUMBERS) + 4)
    keys = set()
    for who, topic, payload in cmds:
        assert topic == f"harvest/{w['board']}/cmd", who
        msg = json.loads(payload)
        assert not [e.message for e in CMD.iter_errors(msg)], (who, payload)
        assert 1 <= msg["args"]["area"] <= len(w["areas"])
        if msg["cmd"] == "area_set" and msg["args"]["key"] in limits:
            lo, hi = limits[msg["args"]["key"]]
            assert lo <= msg["args"]["value"] <= hi, (who, payload)
            keys.add(msg["args"]["key"])
    assert keys == set(limits)   # every setting has a control


def test_area_numbers_show_and_send_the_same_units(area_pkg):
    """A number reads the board's value and sends it back unchanged: 24.5 C
    shown is 245 sent, 6:00 shown as 6 h is 360 minutes sent."""
    w, pkg, _ = area_pkg
    hass = h.Hass()
    _, msg = climates()[0]
    for _, e in entities(pkg):
        if not e["default_entity_id"].startswith("number.") or "_area_" not in e["default_entity_id"]:
            continue
        shown = hass.render(e["value_template"], value_json=msg)
        sent = json.loads(hass.render(e["command_template"], value=shown))
        area = sent["args"]["area"] - 1
        assert sent["args"]["value"] == msg["areas"][area]["set"][sent["args"]["key"]], e["default_entity_id"]


def test_the_phase_and_fan_selects_send_the_boards_numbers(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    b = mp.slug(w["board"])
    flower = json.loads(hass.render(get[f"select.harvest_{b}_area_2_phase"]["command_template"], value="flower"))
    assert flower["args"] == {"area": 2, "key": "phase", "value": 1}
    cycle = json.loads(hass.render(get[f"select.harvest_{b}_area_1_fan_mode"]["command_template"], value="cycle"))
    assert cycle["args"] == {"area": 1, "key": "fan_mode", "value": 2}


def test_the_area_dashboard_only_shows_what_the_package_makes(area_pkg):
    w, pkg, dash = area_pkg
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
    assert used <= made, used - made
    assert [v["path"] for v in dash["views"]] == ["garden", "areas"]
    assert len(dash["views"][1]["cards"]) == len(w["areas"])


# ---- plants and reservoirs ----

def plant_states(base, fed=True):
    states = {f"input_number.{base}_pot_l": "11.0", f"input_number.{base}_dry_alert_pct": "15.0",
              f"input_number.{base}_max_waterings_day": "2.5", f"input_number.{base}_feed_every_days": "7.0",
              f"input_number.{base}_max_ec": "2.2", f"input_number.{base}_last_feed_ec": "1.6",
              f"input_number.{base}_last_feed_ph": "6.1", f"input_number.{base}_last_feed_ml_per_l": "2.5",
              f"input_text.{base}_last_feed_note": "Grow A+B week 3"}
    attrs = {(f"input_datetime.{base}_last_feed", "timestamp"): 1767110000.0 if fed else None}
    return states, attrs


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_each_plant_sends_ark_its_settings_and_last_feed_as_the_contract_says(wiring, pkg, dash):
    plant = h.validator("harvest.plant")
    autos = [a for a in pkg["automation"] if a["id"].endswith("_publish_plant")]
    assert len(autos) == len(wiring["zones"])
    for i, a in enumerate(autos):
        base = f"harvest_{mp.slug(wiring['board'])}_zone_{i + 1}"
        step = a["actions"][0]["data"]
        assert step["topic"] == f"harvest/{wiring['board']}/plant/{i + 1}" and step["retain"] is True
        for fed in (True, False):
            states, attrs = plant_states(base, fed)
            msg = json.loads(Hass(states, attrs).render(step["payload"]))
            assert not [e.message for e in plant.iter_errors(msg)], msg
            assert msg["dry_alert_pct"] == 15 and msg["max_waterings_day"] == 2.5
            assert (msg["last_feed"] is not None) == fed
        # A feed interval typed with a fraction is sent as whole days, which the contract needs.
        states, attrs = plant_states(base)
        states[f"input_number.{base}_feed_every_days"] = "3.5"
        states[f"input_number.{base}_dry_alert_pct"] = "12.5"
        msg = json.loads(Hass(states, attrs).render(step["payload"]))
        assert not [e.message for e in plant.iter_errors(msg)], msg
        assert (msg["feed_every_days"], msg["dry_alert_pct"]) == (3, 12)
        # A brand-new Home Assistant: every helper unknown. Still a valid message, every alert off.
        msg = json.loads(Hass().render(step["payload"]))
        assert plant.is_valid(msg) and msg["last_feed"] is None and msg["pot_l"] == 0
        watched = a["triggers"][0]["entity_id"]
        assert f"input_datetime.{base}_last_feed" in watched
        assert set(watched) <= made_by(pkg)


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_recording_a_feed_fills_the_helpers_and_the_date_last(wiring, pkg, dash):
    for i in range(len(wiring["zones"])):
        base = f"harvest_{mp.slug(wiring['board'])}_zone_{i + 1}"
        script = pkg["script"][f"{base}_record_feed"]
        targets = [st["target"]["entity_id"] for st in script["sequence"]]
        assert targets[-1] == f"input_datetime.{base}_last_feed"   # the change that sends it, after the rest
        assert set(targets) <= made_by(pkg)
        note = next(st for st in script["sequence"] if st["action"] == "input_text.set_value")
        cleaned = Hass().render(note["data"]["value"], note='Fed "A" \\ B' + "x" * 80)
        assert '"' not in cleaned and "\\" not in cleaned and len(cleaned) <= 60
        assert h.validator("harvest.plant").is_valid({**json.loads(Hass(*plant_states(base)).render(
            next(a for a in pkg["automation"] if a["id"] == f"{base}_publish_plant")["actions"][0]["data"]["payload"])),
            "last_feed": {"at": 1767110000, "ec": 1.6, "ph": 6.1, "ml_per_l": 2.5, "note": cleaned}})


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_each_reservoir_fill_reaches_ark_as_the_contract_says(wiring, pkg, dash):
    tank = h.validator("harvest.tank")
    for i in range(len(wiring["reservoirs"])):
        base = f"harvest_{mp.slug(wiring['board'])}_res_{i + 1}"
        a = next(a for a in pkg["automation"] if a["id"] == f"{base}_publish_tank")
        states = {f"input_boolean.{base}_nutrients": "on", f"input_number.{base}_ec": "1.8",
                  f"input_number.{base}_ph": "5.9", f"input_number.{base}_ml_per_l": "3.0",
                  f"input_text.{base}_note": "Flower mix"}
        attrs = {(f"input_datetime.{base}_filled", "timestamp"): 1767000000.0}
        msg = json.loads(Hass(states, attrs).render(a["actions"][0]["data"]["payload"]))
        assert not [e.message for e in tank.iter_errors(msg)], msg
        assert msg["nutrients"] is True and msg["ec"] == 1.8
        # Never filled yet: nothing is sent, rather than a fill dated 1970.
        assert Hass().render(a["conditions"][0]["value_template"]) == "False"
        assert Hass(states, attrs).render(a["conditions"][0]["value_template"]) == "True"


@pytest.mark.parametrize("wiring,pkg,dash", packages())
def test_each_plants_drying_record_renders_from_what_the_exporter_sends(wiring, pkg, dash):
    hass = Hass()
    msgs = h.examples("valid", "harvest.plantstats")
    for i in range(len(wiring["zones"])):
        topic = f"harvest/{wiring['board']}/plantstats/{i + 1}"
        ents = [(p, e) for p, e in entities(pkg) if e.get("state_topic") == topic]
        assert len(ents) == 6
        for name, msg in msgs:
            for platform, e in ents:
                out = hass.render(e["value_template"], value_json=msg)
                if "json_attributes_template" in e:
                    json.loads(hass.render(e["json_attributes_template"], value_json=msg))
                if platform == "binary_sensor":
                    assert out in ("ON", "OFF")
                elif e.get("device_class") == "timestamp":
                    assert out == "None" or re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\+00:00", out), out
                else:
                    assert out == "None" or re.fullmatch(r"-?\d+(\.\d+)?", out), (e["default_entity_id"], out)
