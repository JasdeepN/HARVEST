"""Mosquitto with Harvest's ACL, on real sockets: each board publishes only
its own topics and reads only its own commands, Home Assistant can command
but can't pose as a board, and the exporter reads and nothing more.

Needs mosquitto and mosquitto_passwd. Skipped without them, except in CI,
where a missing broker fails the run."""
import os
import pwd
import shutil
import socket
import subprocess
import time
from pathlib import Path

import paho.mqtt.client as mqtt
import pytest

import helpers as h

MOSQUITTO = shutil.which("mosquitto") or ("/usr/sbin/mosquitto" if Path("/usr/sbin/mosquitto").exists() else None)
if not MOSQUITTO or not shutil.which("mosquitto_passwd"):
    if os.environ.get("CI"):
        pytest.fail("mosquitto is not installed", pytrace=False)
    pytest.skip("mosquitto is not installed", allow_module_level=True)

USERS = ["home-1", "farm", "home-gw", "homeassistant", "harvest-exporter"]
WAIT = 1.5


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@pytest.fixture(scope="module")
def port(tmp_path_factory):
    tmp = tmp_path_factory.mktemp("mqtt")
    acl = (h.ARK / "mosquitto" / "harvest.acl").read_text()
    # A second board, set up the way the ACL file says to add one.
    acl += "\nuser farm\n" + "".join(f"topic write harvest/farm/{t}\n" for t in ("status", "event", "reply", "avail"))
    acl += "topic read harvest/farm/cmd\n"
    (tmp / "harvest.acl").write_text(acl)
    for i, u in enumerate(USERS):
        subprocess.run(["mosquitto_passwd", *(["-c"] if i == 0 else []), "-b", str(tmp / "passwd"), u, f"{u}-pw"],
                       check=True)
    os.chmod(tmp / "passwd", 0o600)
    os.chmod(tmp / "harvest.acl", 0o600)
    p = free_port()
    conf = (h.ARK / "mosquitto" / "test.conf").read_text().replace("/mosquitto/config", str(tmp))
    conf = conf.replace("listener 1883", f"listener {p} 127.0.0.1")
    (tmp / "m.conf").write_text(f"user {pwd.getpwuid(os.geteuid()).pw_name}\n" + conf)
    # Run a copy: Ubuntu's AppArmor profile for /usr/sbin/mosquitto only lets
    # it read config under /etc/mosquitto, and the profile follows the path.
    broker = tmp / "mosquitto"
    shutil.copy2(MOSQUITTO, broker)
    proc = subprocess.Popen([str(broker), "-c", str(tmp / "m.conf")], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    end = time.time() + 10
    while True:
        try:
            socket.create_connection(("127.0.0.1", p), 0.2).close()
            break
        except OSError:
            if proc.poll() is not None or time.time() > end:
                raise RuntimeError(proc.stdout.read() if proc.poll() is not None else "mosquitto didn't start")
            time.sleep(0.05)
    yield p
    proc.terminate()
    proc.wait(5)


class Client:
    def __init__(self, port, user, password=None, subscribe=()):
        self.got = []
        self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        self.c.username_pw_set(user, password if password is not None else f"{user}-pw")
        self.rc = None
        self.c.on_connect = lambda c, u, f, rc, p: setattr(self, "rc", rc)
        self.c.on_message = lambda c, u, m: self.got.append((m.topic, m.payload.decode()))
        self.c.connect("127.0.0.1", port)
        self.c.loop_start()
        end = time.time() + 5
        while self.rc is None and time.time() < end:
            time.sleep(0.02)
        for t in subscribe:
            self.c.subscribe(t, 1)
        time.sleep(0.2)

    def pub(self, topic, payload="x"):
        self.c.publish(topic, payload, qos=1).wait_for_publish(2)

    def close(self):
        self.c.loop_stop()
        self.c.disconnect()


def heard(listener, topic, payload):
    end = time.time() + WAIT
    while time.time() < end:
        if (topic, payload) in listener.got:
            return True
        time.sleep(0.05)
    return False


def test_no_anonymous_or_wrong_password(port):
    c = Client(port, "home-1", "wrong")
    assert c.rc is not None and c.rc.is_failure
    c.close()


def test_who_may_publish_what(port):
    ha = Client(port, "homeassistant", subscribe=["harvest/#"])
    cases = [
        ("home-1", "harvest/home-1/status", True),
        ("home-1", "harvest/home-1/reply", True),
        ("home-1", "harvest/farm/status", False),      # no posing as another board
        ("home-1", "harvest/farm/cmd", False),         # no commanding another board
        ("home-1", "harvest/home-1/cmd", False),       # nor itself
        ("homeassistant", "harvest/home-1/cmd", True),
        ("homeassistant", "harvest/farm/cmd", True),
        ("homeassistant", "harvest/home-1/status", False),   # can't fake a board's state
        ("harvest-exporter", "harvest/home-1/cmd", False),   # read only
        ("harvest-exporter", "harvest/home-1/status", False),
        ("farm", "harvest/farm/event", True),
        ("home-gw", "harvest/home-gw/readings", True),
        ("home-gw", "harvest/home-gw/avail", True),
        ("home-gw", "harvest/home-gw/status", False),    # a gateway can't pose as a controller
        ("home-gw", "harvest/home-1/readings", False),   # nor as another gateway or board
        ("home-gw", "harvest/home-1/cmd", False),        # nor command one
        ("home-1", "harvest/home-gw/readings", False),   # nor can a board fake the gateway's readings
        ("homeassistant", "harvest/home-gw/readings", False),
        ("home-1", "harvest/home-1/climate", True),
        ("home-1", "harvest/farm/climate", False),      # no faking another board's climate
        ("homeassistant", "harvest/home-1/climate", False),
        ("homeassistant", "harvest/home-1/plant/2", True),
        ("homeassistant", "harvest/home-1/tank/1", True),
        ("homeassistant", "harvest/home-1/plantstats/2", False),   # the record is Ark's own
        ("home-1", "harvest/home-1/plant/2", False),    # a board can't change a plant's alerts
        ("home-1", "harvest/home-1/plantstats/2", False),
        ("harvest-exporter", "harvest/home-1/plantstats/2", True),
        ("harvest-exporter", "harvest/home-1/plant/2", False),
        ("harvest-exporter", "harvest/home-1/climate", False),
    ]
    for i, (user, topic, allowed) in enumerate(cases):
        c = Client(port, user)
        payload = f"{user}-{i}"
        c.pub(topic, payload)
        assert heard(ha, topic, payload) == allowed, (user, topic)
        c.close()
    ha.close()


def test_a_gateway_reads_nothing(port):
    gw = Client(port, "home-gw", subscribe=["harvest/#"])
    ha = Client(port, "homeassistant")
    ha.pub("harvest/home-gw/cmd", "for-gw")
    ha.pub("harvest/home-1/cmd", "for-home-1")
    assert not heard(gw, "harvest/home-gw/cmd", "for-gw")
    assert not heard(gw, "harvest/home-1/cmd", "for-home-1")
    gw.close()
    ha.close()


def test_boards_read_only_their_own_commands(port):
    board = Client(port, "home-1", subscribe=["harvest/+/cmd", "harvest/home-1/cmd"])
    ha = Client(port, "homeassistant")
    ha.pub("harvest/home-1/cmd", "for-home-1")
    ha.pub("harvest/farm/cmd", "for-farm")
    assert heard(board, "harvest/home-1/cmd", "for-home-1")
    assert not heard(board, "harvest/farm/cmd", "for-farm")
    board.close()
    ha.close()


def test_the_exporter_reads_status_events_and_availability_only(port):
    ex = Client(port, "harvest-exporter", subscribe=["harvest/+/status", "harvest/+/event", "harvest/+/avail",
                                                     "harvest/+/readings", "harvest/+/cmd"])
    board = Client(port, "home-1")
    ha = Client(port, "homeassistant")
    for kind in ("status", "event", "avail"):
        board.pub(f"harvest/home-1/{kind}", kind)
        assert heard(ex, f"harvest/home-1/{kind}", kind)
    gw = Client(port, "home-gw")
    gw.pub("harvest/home-gw/readings", "readings")
    assert heard(ex, "harvest/home-gw/readings", "readings")
    ha.pub("harvest/home-1/cmd", "secret-cmd")
    assert not heard(ex, "harvest/home-1/cmd", "secret-cmd")
    for c in (ex, board, ha, gw):
        c.close()


def test_the_exporter_hears_climate_and_what_home_assistant_keeps_for_plants(port):
    ex = Client(port, "harvest-exporter", subscribe=["harvest/+/climate", "harvest/+/plant/+", "harvest/+/tank/+"])
    board = Client(port, "home-1")
    ha = Client(port, "homeassistant")
    board.pub("harvest/home-1/climate", "climate")
    ha.pub("harvest/home-1/plant/3", "plant")
    ha.pub("harvest/home-1/tank/2", "tank")
    assert heard(ex, "harvest/home-1/climate", "climate")
    assert heard(ex, "harvest/home-1/plant/3", "plant")
    assert heard(ex, "harvest/home-1/tank/2", "tank")
    for c in (ex, board, ha):
        c.close()
