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
