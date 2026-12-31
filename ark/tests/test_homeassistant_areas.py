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


# ---- areas and outlets ----

def test_the_area_wiring_has_both_kinds_of_switching(area_pkg):
    w, pkg, dash = area_pkg
    assert len(w["areas"]) == 2
    assert {k for o in w["outlets"] for k in ("plug", "out") if k in o} == {"plug", "out"}
    assert len({o["area"] for o in w["outlets"]}) == 2


def test_every_area_and_outlet_reading_renders_for_the_boards_real_climate(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    topic = f"harvest/{w['board']}/climate"
    climate_entities = [(p, e) for p, e in entities(pkg) if e.get("state_topic") == topic]
    assert len(climate_entities) > 15 * len(w["outlets"])
    for name, msg in climates():
        assert msg["board"] == w["board"]
        for platform, e in climate_entities:
            out = hass.render(e["value_template"], value_json=msg)
            if "json_attributes_template" in e:
                json.loads(hass.render(e["json_attributes_template"], value_json=msg))
            if platform in ("binary_sensor", "switch"):
                assert out in ("ON", "OFF"), (e["default_entity_id"], name, out)
            elif platform == "select" or e.get("device_class") == "enum":
                assert out in e["options"], (e["default_entity_id"], name, out)
            else:
                assert out == "None" or re.fullmatch(r"-?\d+(\.\d+)?", out), (e["default_entity_id"], name, out)


def test_each_entity_reads_its_own_area_and_outlet(area_pkg):
    """The package finds an outlet by its place in the board's list; a wrong
    place would show the heater's state as the light's."""
    w, pkg, _ = area_pkg
    hass = h.Hass()
    b = mp.slug(w["board"])
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    for name, msg in climates():
        for o in msg["outlets"]:
            ob = f"harvest_{b}_outlet_{o['n']}"
            assert hass.render(get[f"sensor.{ob}_why"]["value_template"], value_json=msg) == o["why"]
            assert hass.render(get[f"select.{ob}_role"]["value_template"], value_json=msg) == o["role"]
            assert hass.render(get[f"binary_sensor.{ob}_alarm"]["value_template"], value_json=msg) == \
                ("ON" if o["alarms"] else "OFF"), (name, o["name"])
            assert get[f"select.{ob}_role"]["device"]["name"] == o["name"]
            assert get[f"select.{ob}_role"]["device"]["via_device"] == f"harvest_{b}_area_{o['area']}"
        for a in msg["areas"]:
            t = get[f"number.harvest_{b}_area_{a['n']}_too_hot_at"]
            assert float(hass.render(t["value_template"], value_json=msg)) == a["set"]["max_temp_c10"] / 10


def test_a_tripped_heater_shows_its_alarm(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    msg = dict(climates())["harvest.climate__heater_draws_nothing.json"]
    b = mp.slug(w["board"])
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    heater = next(o for o in msg["outlets"] if o["role"] == "heater")
    assert heater["alarms"] == ["no_power"]
    e = get[f"binary_sensor.harvest_{b}_outlet_{heater['n']}_alarm"]
    assert hass.render(e["value_template"], value_json=msg) == "ON"
    assert json.loads(hass.render(e["json_attributes_template"], value_json=msg)) == {"alarms": ["no_power"]}


def test_a_lost_air_sensor_shows_a_problem_and_unknown_never_zero(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    msg = dict(climates())["harvest.climate__no_clock_no_air_plug_unreachable.json"]
    b = mp.slug(w["board"])
    assert msg["areas"][1]["air"]["ok"] is False
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    assert hass.render(get[f"binary_sensor.harvest_{b}_area_2_no_air"]["value_template"], value_json=msg) == "ON"
    assert hass.render(get[f"sensor.harvest_{b}_area_2_temperature"]["value_template"], value_json=msg) == "None"
    unreachable = [o["n"] for o in msg["outlets"] if "plug" in o and not o["reachable"]]
    assert unreachable
    for n in unreachable:
        assert hass.render(get[f"binary_sensor.harvest_{b}_outlet_{n}_plug_problem"]["value_template"],
                           value_json=msg) == "ON"


def board_hard_limits(kind):
    """The climate schema's settings ranges, which mirror hv_limits.h."""
    items = h.schema("harvest.climate")["properties"][kind]["items"]["properties"]["set"]["properties"]
    return {k: (v["minimum"], v["maximum"]) for k, v in items.items() if "minimum" in v}


def test_every_climate_control_sends_a_command_the_board_takes_within_its_limits(area_pkg):
    w, pkg, _ = area_pkg
    area_limits, outlet_limits = board_hard_limits("areas"), board_hard_limits("outlets")
    cmds = [c for c in rendered_commands(w, pkg) if '"area_' in c[2] or '"outlet_' in c[2]]
    assert len(cmds) > len(w["outlets"]) * (len(mp.OUTLET_NUMBERS) + 4)
    keys = {"area": set(), "outlet": set()}
    for who, topic, payload in cmds:
        assert topic == f"harvest/{w['board']}/cmd", who
        msg = json.loads(payload)
        assert not [e.message for e in CMD.iter_errors(msg)], (who, payload)
        args = msg["args"]
        if msg["cmd"].startswith("area_"):
            assert 1 <= args["area"] <= len(w["areas"])
            limits, kind = area_limits, "area"
        else:
            assert 1 <= args["outlet"] <= len(w["outlets"])
            limits, kind = outlet_limits, "outlet"
        if msg["cmd"].endswith("_set") and args["key"] in limits and isinstance(args["value"], int):
            lo, hi = limits[args["key"]]
            assert lo <= args["value"] <= hi, (who, payload)
            keys[kind].add(args["key"])
    assert keys["area"] == set(area_limits)       # every setting has a control
    assert keys["outlet"] == set(outlet_limits) - {"fan_mode"}   # fan_mode goes by name, from a select


def test_numbers_show_and_send_the_same_units(area_pkg):
    """A number reads the board's value and sends it back unchanged: 24.5 C
    shown is 245 sent, 6:00 shown as 6 h is 360 minutes sent, 1200 ppm shown
    is 12000 sent."""
    w, pkg, _ = area_pkg
    hass = h.Hass()
    checked = 0
    for _, msg in climates():
        for _, e in entities(pkg):
            eid = e["default_entity_id"]
            if not eid.startswith("number.") or not ("_area_" in eid or "_outlet_" in eid):
                continue
            shown = hass.render(e["value_template"], value_json=msg)
            sent = json.loads(hass.render(e["command_template"], value=shown))
            a = sent["args"]
            src = msg["areas"][a["area"] - 1] if "area" in a else msg["outlets"][a["outlet"] - 1]
            assert a["value"] == src["set"][a["key"]], eid
            checked += 1
    assert checked > 100


def test_selects_send_what_the_board_takes(area_pkg):
    w, pkg, _ = area_pkg
    hass = h.Hass()
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    b = mp.slug(w["board"])
    flower = json.loads(hass.render(get[f"select.harvest_{b}_area_2_phase"]["command_template"], value="flower"))
    assert flower["args"] == {"area": 2, "key": "phase", "value": 1}
    role = json.loads(hass.render(get[f"select.harvest_{b}_outlet_9_role"]["command_template"], value="fan"))
    assert role["args"] == {"outlet": 9, "key": "role", "value": "fan"}
    for _, e in entities(pkg):
        if e["default_entity_id"].startswith(f"select.harvest_{b}_outlet_"):
            for opt in e["options"]:
                msg = json.loads(hass.render(e["command_template"], value=opt))
                assert CMD.is_valid(msg), (e["default_entity_id"], opt)


def rule_script(w, pkg):
    return pkg["script"][f"harvest_{mp.slug(w['board'])}_set_rule"]


def test_the_rule_script_sends_jas_example_in_the_boards_units(area_pkg):
    """Over 23 C run the flower AC; while it runs hold the pump off; VPD
    under 1.2 kPa by day turns the dehumidifier on."""
    w, pkg, _ = area_pkg
    hass = h.Hass()
    step = rule_script(w, pkg)["sequence"][0]["data"]
    ac = next(i + 1 for i, o in enumerate(w["outlets"]) if o["name"] == "Flower AC")
    sent = [json.loads(hass.render(step["payload"], **f)) for f in (
        dict(rule=1, outlet=str(ac), action="on", src1="temp", of1=2, op1="above", value1=23, band1=0.5),
        dict(rule=2, on=True, outlet="9", action="off", hold=60, src1="outlet_on", of1=ac, op1="is", value1=1,
             band1=2, src2="none", src3="none"),          # a band typed for an on/off reading is dropped
        dict(rule=3, outlet="8", action="on", src1="vpd", of1=2, op1="below", value1=1.2, band1=0.05,
             src2="day", of2=2, op2="is", value2=1, src3="temp_rate", of3=2, op3="above", value3=-0.5, band3=0.2),
    )]
    for msg in sent:
        assert not [e.message for e in CMD.iter_errors(msg)], msg
    assert sent[0]["args"] == {"rule": 1, "on": True, "outlet": ac, "action": "on", "hold_s": 0,
                               "when": [{"src": "temp", "of": 2, "op": "above", "value": 230, "band": 5}]}
    assert sent[1]["args"]["when"] == [{"src": "outlet_on", "of": ac, "op": "is", "value": 1, "band": 0}]
    assert sent[1]["args"]["hold_s"] == 60 and sent[1]["args"]["action"] == "off"
    assert sent[2]["args"]["when"] == [{"src": "vpd", "of": 2, "op": "below", "value": 120, "band": 5},
                                       {"src": "day", "of": 2, "op": "is", "value": 1, "band": 0},
                                       {"src": "temp_rate", "of": 2, "op": "above", "value": -5, "band": 2}]
    # Every outlet the script offers is one the wiring has, by number.
    opts = rule_script(w, pkg)["fields"]["outlet"]["selector"]["select"]["options"]
    assert [o["value"] for o in opts] == [str(i + 1) for i in range(len(w["outlets"]))]
    assert set(mp.RULE_SOURCES) == set(h.schema("cmd")["allOf"][-2]["then"]["properties"]["args"]["properties"]
                                       ["when"]["items"]["properties"]["src"]["enum"])


def test_the_rules_card_reads_the_boards_rules_in_words(area_pkg):
    w, pkg, dash = area_pkg
    b = mp.slug(w["board"])
    msg = dict(climates())["harvest.climate__rules_and_vpd.json"]
    get = {e["default_entity_id"]: e for _, e in entities(pkg)}
    sensor = get[f"sensor.harvest_{b}_rules"]
    assert h.Hass().render(sensor["value_template"], value_json=msg) == str(len(msg["rules"]))
    attrs = json.loads(h.Hass().render(sensor["json_attributes_template"], value_json=msg))
    card = dash["views"][1]["cards"][-1]["cards"][0]
    text = Hass(attrs={(f"sensor.harvest_{b}_rules", k): v for k, v in attrs.items()}).render(card["content"])
    lines = text.splitlines()
    assert len(lines) == len(msg["rules"])
    assert lines[0].startswith("1. Turn on **Flower AC** when Flower temperature at or above 23.0")
    assert lines[0].endswith(", applies now")
    assert lines[1].startswith("2. Hold off **Flower pump** when Flower AC outlet on is 1")
    assert "Veg co2 at or above 1000 and Veg light schedule on is 1, kept 120 s (off)" in lines[2]
    empty = Hass().render(card["content"])
    assert empty.startswith("No rules yet")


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
    assert len(dash["views"][1]["cards"]) == len(w["areas"]) + 1          # each area, then the rules
    shown = sum(len(c["cards"]) for c in dash["views"][1]["cards"][:-1])
    assert shown == 3 * len(w["areas"]) + len(w["outlets"])    # every outlet's settings are on the page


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
