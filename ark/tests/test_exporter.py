"""The exporter against the contract's examples and the firmware's own
payloads: every good message is read, every bad one is dropped without
touching what's recorded, nulls stay missing, and a silent board's readings
go stale."""
import json

import pytest

import harvest_exporter as hx
import helpers as h


class Clock:
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t


@pytest.fixture
def state():
    validators = hx.load_validators(h.CONTRACT / "schemas")
    clock = Clock()
    s = hx.HarvestState(validators, stale_s=60, clock=clock)
    s.clock_obj = clock
    return s


def send(state, board, kind, msg):
    state.handle(f"harvest/{board}/{kind}", json.dumps(msg).encode() if not isinstance(msg, bytes) else msg)


def value(exp, metric, **labels):
    want = tuple(sorted((k, str(v)) for k, v in labels.items()))
    return exp.samples().get((metric, want))


def count(exp, metric, **labels):
    return value(exp, metric, **labels) or 0.0


ALL_STATUS = h.examples("valid", "harvest.status") + h.firmware_payloads("harvest.status__")


@pytest.mark.parametrize("name,msg", ALL_STATUS, ids=[n for n, _ in ALL_STATUS])
def test_every_good_status_is_read_and_every_metric_is_declared(state, name, msg):
    send(state, msg["board"], "status", msg)
    assert count(state, "harvest_messages_total", board=msg["board"], kind="status") == 1
    samples = state.samples()
    for (metric, _), _v in samples.items():
        assert metric in hx.METRICS, metric
    for z in msg["zones"]:
        got = value(state, "harvest_zone_moisture_percent", board=msg["board"], zone=z["n"], name=z["name"])
        assert got == (None if z["moisture_pct"] is None else float(z["moisture_pct"]))   # null stays missing
        states = [st for st in hx.ZONE_STATES
                  if value(state, "harvest_zone_state", board=msg["board"], zone=z["n"], name=z["name"], state=st) == 1]
        assert states == [z["state"]]
    for p in msg["sensors"]:
        assert value(state, "harvest_sensor_ok", board=msg["board"], sensor=p["n"]) == float(p["ok"])
    for r in msg["reservoirs"]:
        want = "unknown" if r["low"] is None else ("low" if r["low"] else "ok")
        shown = [st for st in hx.RES_STATES if value(state, "harvest_reservoir_state", board=msg["board"],
                                                     reservoir=r["n"], name=r["name"], state=st) == 1]
        assert shown == [want]
    if msg["air"]["co2_ppm"] is None:
        assert value(state, "harvest_air_co2_ppm", board=msg["board"]) is None


INVALID = h.examples("invalid", "harvest.status")


@pytest.mark.parametrize("name,msg", INVALID, ids=[n for n, _ in INVALID])
def test_a_bad_status_is_dropped_and_the_last_good_one_stands(state, name, msg):
    good = h.examples("valid", "harvest.status")[0][1]
    board = good["board"]
    send(state, board, "status", good)
    before = {k: v for k, v in state.samples().items() if not k[0].startswith("harvest_messages")}
    send(state, board, "status", msg)
    after = {k: v for k, v in state.samples().items() if not k[0].startswith("harvest_messages")}
    assert count(state, "harvest_messages_rejected_total", board=board, kind="status", reason="contract") == 1
    assert {k: v for k, v in after.items() if k[0] != "harvest_last_message_timestamp_seconds"} == \
           {k: v for k, v in before.items() if k[0] != "harvest_last_message_timestamp_seconds"}


def test_not_json_is_counted_apart(state):
    send(state, "home-1", "status", b"{not json")
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="status", reason="json") == 1
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="status", reason="contract") == 0


def test_a_status_on_another_boards_topic_is_refused(state):
    msg = h.examples("valid", "harvest.status")[0][1]
    send(state, "farm", "status", msg)   # says home-1, arrives as farm
    assert count(state, "harvest_messages_rejected_total", board="farm", kind="status", reason="contract") == 1
    assert value(state, "harvest_uptime_seconds", board="farm") is None
    assert value(state, "harvest_uptime_seconds", board=msg["board"]) is None


def test_two_boards_are_kept_apart(state):
    a = h.examples("valid", "harvest.status")[0][1]
    b = dict(a, board="farm", uptime_s=7)
    send(state, a["board"], "status", a)
    send(state, "farm", "status", b)
    assert value(state, "harvest_uptime_seconds", board=a["board"]) == a["uptime_s"]
    assert value(state, "harvest_uptime_seconds", board="farm") == 7


def test_readings_go_stale_but_the_last_seen_time_stays(state):
    msg = h.examples("valid", "harvest.status")[0][1]
    send(state, msg["board"], "status", msg)
    state.clock_obj.t += 61
    assert value(state, "harvest_uptime_seconds", board=msg["board"]) is None
    assert value(state, "harvest_last_message_timestamp_seconds", board=msg["board"]) == 1000.0


def test_events_count_doses_and_soak_results(state):
    for name, ev in h.examples("valid", "harvest.event"):
        send(state, "home-1", "event", ev)
    dose = dict(h.examples("valid", "harvest.event")[1][1])
    assert dose["ev"] == "dose_done"
    send(state, "home-1", "event", dose)
    assert count(state, "harvest_events_total", board="home-1", ev="dose_done") == 2
    assert count(state, "harvest_dose_seconds_total", board="home-1", zone=dose["zone"],
                 manual="true" if dose["manual"] else "false") == 2 * dose["s"]
    for name, ev in h.examples("invalid", "harvest.event"):
        send(state, "home-1", "event", ev)
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="event", reason="contract") == \
        len(h.examples("invalid", "harvest.event"))


def test_availability(state):
    state.handle("harvest/home-1/avail", b"online")
    assert value(state, "harvest_board_online", board="home-1") == 1
    state.handle("harvest/home-1/avail", b"offline")
    assert value(state, "harvest_board_online", board="home-1") == 0
    state.handle("harvest/home-1/avail", b"maybe")
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="avail", reason="contract") == 1


def test_other_topics_are_ignored(state):
    state.handle("harvest/home-1/cmd", b"{}")
    state.handle("tank/status", b"{}")
    state.handle("harvest/a/b/status", b"{}")
    assert state.samples() == {}


def test_the_collector_exposes_every_sample():
    from prometheus_client import CollectorRegistry, generate_latest
    st = hx.HarvestState(hx.load_validators(h.CONTRACT / "schemas"))
    for name, msg in h.firmware_payloads("harvest.status__ark_home_1_leak"):
        st.handle(f"harvest/{msg['board']}/status", json.dumps(msg).encode())
    reg = CollectorRegistry()
    reg.register(hx.Collector(st))
    text = generate_latest(reg).decode()
    assert 'harvest_node_battery_volts{board="home-1",name="Bench",node="1"} 3.42' in text
    assert 'harvest_zone_locked{board="home-1",name="Plant 3",reason="no_rise",zone="3"} 1.0' in text


# ---- sensor gateway readings ----

ALL_READINGS = h.examples("valid", "harvest.readings") + h.firmware_payloads("harvest.readings__")


@pytest.mark.parametrize("name,msg", ALL_READINGS, ids=[n for n, _ in ALL_READINGS])
def test_every_good_readings_message_is_read_as_sent(state, name, msg):
    board = msg["board"]
    send(state, board, "readings", msg)
    assert count(state, "harvest_messages_total", board=board, kind="readings") == 1
    for (metric, _), _v in state.samples().items():
        assert metric in hx.METRICS, metric
    assert value(state, "harvest_last_message_timestamp_seconds", board=board) == 1000.0   # counts as alive
    assert value(state, "harvest_gateway_unpaired_node_messages", board=board) == msg["unpaired_node_msgs"]
    for n in msg["nodes"]:
        lab = {"board": board, "node": n["n"], "name": n["name"]}
        assert value(state, "harvest_gateway_node_heard", **lab) == float(n["heard"])
        age = value(state, "harvest_gateway_node_age_seconds", **lab)
        assert age == (None if n["age_s"] is None else float(n["age_s"]))          # null stays missing
        volts = value(state, "harvest_gateway_node_battery_volts", **lab)
        assert volts == (None if n["battery_mv"] is None else n["battery_mv"] / 1000.0)
        levels = [lv for lv in hx.BATT_LEVELS if value(state, "harvest_gateway_node_battery_level", level=lv, **lab) == 1]
        assert levels == ([] if n["battery"] is None else [n["battery"]])
        for p in n["probes"]:
            plab = {"probe": p["n"], "sensor": "" if p["sensor"] is None else p["sensor"], **lab}
            raw = value(state, "harvest_gateway_probe_raw", **plab)
            assert raw == (None if p["raw"] is None else float(p["raw"]))
            assert value(state, "harvest_gateway_probe_ok", **plab) == float(p["ok"])
    # A gateway never looks like a garden controller: no board, zone or node-watering metrics.
    assert not any(m.startswith(("harvest_zone_", "harvest_node_", "harvest_sensor_", "harvest_uptime"))
                   for (m, _), _v in state.samples().items())


BAD_READINGS = h.examples("invalid", "harvest.readings")


@pytest.mark.parametrize("name,msg", BAD_READINGS, ids=[n for n, _ in BAD_READINGS])
def test_bad_readings_are_dropped_and_the_last_good_ones_stand(state, name, msg):
    good = h.examples("valid", "harvest.readings")[0][1]
    send(state, good["board"], "readings", good)
    before = {k: v for k, v in state.samples().items() if not k[0].startswith("harvest_messages")}
    send(state, good["board"], "readings", msg)
    after = {k: v for k, v in state.samples().items() if not k[0].startswith("harvest_messages")}
    assert after == before
    assert count(state, "harvest_messages_rejected_total", board=good["board"], kind="readings", reason="contract") == 1


def test_readings_on_another_boards_topic_are_refused(state):
    good = h.examples("valid", "harvest.readings")[0][1]
    send(state, "home-1", "readings", good)                     # names home-gw, sent as home-1
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="readings", reason="contract") == 1
    assert value(state, "harvest_gateway_node_heard", board="home-1", node=1, name="Bench") is None


def test_the_gateway_and_the_controller_hearing_one_node_are_kept_apart(state):
    """The controller can't hear the node (its pots stop watering) while the
    gateway can: Ark must show both, not one over the other."""
    status = next(m for n, m in h.firmware_payloads("harvest.status__ark_") if "nothing_heard" in n)
    readings = next(m for n, m in h.firmware_payloads("harvest.readings__ark_") if n.endswith("_heard.json"))
    send(state, status["board"], "status", status)
    send(state, readings["board"], "readings", readings)
    assert value(state, "harvest_node_heard", board="home-1", node=1, name="Bench") == 0.0
    assert value(state, "harvest_gateway_node_heard", board="home-gw", node=1, name="Bench") == 1.0
    assert value(state, "harvest_gateway_node_heard", board="home-1", node=1, name="Bench") is None


def test_a_quiet_gateways_readings_go_stale(state):
    msg = next(m for n, m in h.firmware_payloads("harvest.readings__ark_") if n.endswith("_heard.json"))
    send(state, msg["board"], "readings", msg)
    lab = {"board": msg["board"], "node": 1, "name": "Bench", "probe": 1, "sensor": 1}
    assert value(state, "harvest_gateway_probe_raw", **lab) is not None
    state.clock_obj.t += 61
    assert value(state, "harvest_gateway_probe_raw", **lab) is None
    assert value(state, "harvest_last_message_timestamp_seconds", board=msg["board"]) == 1000.0


# ---- grow areas ----

ALL_CLIMATE = h.examples("valid", "harvest.climate") + h.firmware_payloads("harvest.climate__")


@pytest.mark.parametrize("name,msg", ALL_CLIMATE, ids=[n for n, _ in ALL_CLIMATE])
def test_every_good_climate_report_is_read(state, name, msg):
    send(state, msg["board"], "climate", msg)
    assert count(state, "harvest_messages_total", board=msg["board"], kind="climate") == 1
    for (metric, _), _v in state.samples().items():
        assert metric in hx.METRICS, metric
    for a in msg["areas"]:
        lab = {"board": msg["board"], "grow_area": a["n"], "area_name": a["name"]}
        got = value(state, "harvest_area_temperature_celsius", **lab)
        assert got == (None if a["air"]["temp_c"] is None else float(a["air"]["temp_c"]))
        assert value(state, "harvest_area_max_temperature_celsius", **lab) == a["set"]["max_temp_c10"] / 10
        assert value(state, "harvest_area_vpd_kpa", **lab) == a["air"]["vpd_kpa"]
        assert value(state, "harvest_area_settling", **lab) == float(a["settling"])
        want = a["set"]["vpd_day_x100"] if a["day"] else a["set"]["vpd_night_x100"]
        assert value(state, "harvest_area_vpd_target_kpa", **lab) == want / 100
    names = {a["n"]: a["name"] for a in msg["areas"]}
    day = {a["n"]: a["day"] for a in msg["areas"]}
    for o in msg["outlets"]:
        ol = {"board": msg["board"], "outlet": o["n"], "outlet_name": o["name"], "role": o["role"],
              "grow_area": o["area"], "area_name": names[o["area"]]}
        assert value(state, "harvest_outlet_on", **ol) == float(o["on"])
        assert value(state, "harvest_outlet_reason", why=o["why"], **ol) == 1
        assert value(state, "harvest_outlet_hand", **ol) == float(o["mode"] != "auto")
        for al in ("no_power", "over_power", "on_too_long"):
            assert value(state, "harvest_outlet_alarm", alarm=al, **ol) == float(al in o["alarms"])
        sp = value(state, "harvest_outlet_setpoint", reading=o["set"]["reading"], **ol)
        if o["role"] in ("light", "fan", "other"):
            assert sp is None             # nothing to follow
        else:
            want = o["set"]["day_set"] if day[o["area"]] else o["set"]["night_set"]
            assert sp == want / 10
        if "plug" in o:
            want = None if o["plug_on"] is None else float(o["plug_on"])
            assert value(state, "harvest_outlet_plug_on", **ol) == want
        else:
            assert value(state, "harvest_outlet_plug_reachable", **ol) is None   # the board's own channel
    outlet_names = {o["n"]: o["name"] for o in msg["outlets"]}
    for r in msg["rules"]:
        got = value(state, "harvest_rule_applies", board=msg["board"], rule=r["n"], action=r["action"],
                    outlet_name=outlet_names[r["outlet"]])
        assert got == float(r["applies"] and r["on"])   # a rule switched off never shows as applying


@pytest.mark.parametrize("name,msg", h.examples("invalid", "harvest.climate"))
def test_a_bad_climate_report_is_dropped(state, name, msg):
    send(state, "home-1", "climate", msg)
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="climate", reason="contract") == 1
    assert not any(k[0].startswith("harvest_area") for k in state.samples())


def test_climate_from_a_silent_board_goes_stale_but_its_last_time_stays(state):
    msg = h.examples("valid", "harvest.climate")[-1][1]
    send(state, msg["board"], "climate", msg)
    assert any(k[0] == "harvest_area_temperature_celsius" for k in state.samples())
    state.clock_obj.t += 61
    assert not any(k[0] == "harvest_area_temperature_celsius" for k in state.samples())
    assert value(state, "harvest_climate_last_message_timestamp_seconds", board=msg["board"]) == 1000


def test_a_climate_report_under_another_boards_name_is_refused(state):
    msg = dict(h.examples("valid", "harvest.climate")[-1][1], board="home-2")
    send(state, "home-1", "climate", msg)
    assert count(state, "harvest_messages_rejected_total", board="home-1", kind="climate", reason="contract") == 1


# ---- plants: drying, waterings, feeds ----

def zone_status(reservoir=2):
    """A status with Plant 1 on the given reservoir."""
    msg = json.loads(json.dumps(h.examples("valid", "harvest.status")[0][1]))
    for z in msg["zones"]:
        z["reservoir"] = 1
    msg["zones"][0]["reservoir"] = reservoir
    return msg


def plant(**kw):
    p = {"v": 1, "pot_l": 11, "dry_alert_pct": 15, "max_waterings_day": 2, "feed_every_days": 7, "max_ec": 2.2,
         "last_feed": None}
    p.update(kw)
    return p


def tank(nutrients=True, ec=1.8):
    return {"v": 1, "nutrients": nutrients, "filled_at": 1767000000, "ec": ec, "ph": 6.0, "ml_per_l": 3, "note": "mix"}


def water(state, board, zone, before, after, s=10):
    send(state, board, "event", {"v": 1, "ev": "dose_done", "zone": zone, "s": s, "manual": False, "cut_short": False})
    state.clock_obj.t += 600
    send(state, board, "event", {"v": 1, "ev": "soak_result", "zone": zone, "before_pct": before, "after_pct": after,
                                 "rose": after > before})


def stats(state, board, zone):
    for topic, payload in state.to_publish():
        if topic == f"harvest/{board}/plantstats/{zone}":
            return json.loads(payload)
    return None


def test_drying_speed_and_hours_between_waterings(state):
    st = zone_status()
    board = st["board"]
    send(state, board, "status", st)
    water(state, board, 1, 20, 60)
    first_start = 1000 - 10
    state.clock_obj.t += 10 * 3600 + 10          # the next watering starts 10 h after the soak ended
    second_start = state.clock_obj.t - 10
    water(state, board, 1, 30, 62)
    s = stats(state, board, 1)
    assert s["dryback_pct_h"] == pytest.approx((60 - 30) / 10, abs=0.01)
    assert s["hours_between"] == pytest.approx((second_start - first_start) / 3600, abs=0.01)
    assert s["waterings_per_day"] is None          # under a day of history: not yet a per-day figure
    assert not s["upsize_hint"]
    assert h.validator("harvest.plantstats").is_valid(s)
    assert stats(state, board, 1) is None          # nothing changed: not sent again


def test_a_plant_watered_more_often_than_its_limit_for_a_week_hints_at_a_bigger_pot(state):
    st = zone_status()
    board = st["board"]
    send(state, board, "status", st)
    send(state, board, "plant/1", plant(max_waterings_day=2))
    send(state, board, "plant/2", plant(max_waterings_day=0))   # limit off
    for day in range(8):
        for k in range(3):                          # three a day
            water(state, board, 1, 25, 60)
            water(state, board, 2, 25, 60)
            state.clock_obj.t += 8 * 3600 - 1200
    out = {t: json.loads(p) for t, p in state.to_publish()}
    s1, s2 = out[f"harvest/{board}/plantstats/1"], out[f"harvest/{board}/plantstats/2"]
    assert s1["days_counted"] == 7
    assert s1["waterings_per_day"] == pytest.approx(3, abs=0.2)
    assert s1["upsize_hint"] is True
    assert s2["upsize_hint"] is False
    assert value(state, "harvest_plant_upsize_hint", board=board, zone=1, name=st["zones"][0]["name"]) == 1
    assert value(state, "harvest_plant_setting", board=board, zone=1, name=st["zones"][0]["name"],
                 setting="max_waterings_day") == 2


def test_a_watering_from_the_nutrient_tank_is_a_feed_and_the_later_feed_wins(state):
    st = zone_status(reservoir=2)
    board = st["board"]
    name = st["zones"][0]["name"]
    send(state, board, "status", st)
    send(state, board, "tank/2", tank(nutrients=True, ec=1.8))
    send(state, board, "tank/1", tank(nutrients=False, ec=0.0))
    send(state, board, "plant/1", plant(last_feed={"at": 900, "ec": 1.2, "ph": None, "ml_per_l": None, "note": ""}))
    assert count(state, "harvest_messages_rejected_total", board=board, kind="plant", reason="contract") == 1
    send(state, board, "plant/1", plant(last_feed={"at": 1767000000, "ec": 1.2, "ph": 6.2, "ml_per_l": 2, "note": "by hand"}))
    state.clock_obj.t = 1767100000
    water(state, board, 1, 20, 60)                  # from the nutrient tank
    water(state, board, 2, 20, 60)                  # zone 2 is on plain water
    out = {t: json.loads(p) for t, p in state.to_publish()}
    s1 = out[f"harvest/{board}/plantstats/1"]
    assert (s1["last_fed_how"], s1["last_fed_ec"]) == ("tank", 1.8)
    assert out[f"harvest/{board}/plantstats/2"]["last_fed_how"] is None
    assert value(state, "harvest_plant_last_fed_ec", board=board, zone=1, name=name) == 1.8
    assert value(state, "harvest_tank_nutrients", board=board, reservoir=2) == 1
    state.clock_obj.t += 3600
    send(state, board, "plant/1", plant(last_feed={"at": int(state.clock_obj.t), "ec": 2.4, "ph": 6.0,
                                                   "ml_per_l": 4, "note": "top dress"}))
    s1 = stats(state, board, 1)
    assert (s1["last_fed_how"], s1["last_fed_ec"]) == ("hand", 2.4)


def test_the_plant_records_survive_a_restart(state):
    st = zone_status()
    board = st["board"]
    send(state, board, "status", st)
    water(state, board, 1, 20, 60)
    state.clock_obj.t += 3600
    water(state, board, 1, 40, 60)
    saved = state.dump()
    fresh = hx.HarvestState(state.validators, stale_s=60, clock=state.clock_obj)
    fresh.load(saved)
    send(fresh, board, "status", st)              # names come back with the board's next status
    assert fresh._plant_stats(board, 1, state.clock_obj.t) == state._plant_stats(board, 1, state.clock_obj.t)
    assert fresh._plant_stats(board, 1, state.clock_obj.t)["dryback_pct_h"] is not None


@pytest.mark.parametrize("topic", ["harvest/home-1/plant/0", "harvest/home-1/plant/x", "harvest/home-1/tank/1/extra",
                                   "harvest/home-1/plantstats/1"])
def test_topics_it_doesnt_follow_are_ignored(state, topic):
    state.handle(topic, json.dumps(plant()).encode())
    assert not state.samples()
