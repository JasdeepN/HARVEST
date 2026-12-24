"""Prometheus rules and the Alertmanager route, with Prometheus's and
Alertmanager's own tools: the rules load, every alert fires and stays quiet
when it should (promtool's unit tests), every alert has one, and each lands
on the right Pushover receiver. Also checks that every metric the rules and
the Grafana dashboard use is one the exporter makes, so a renamed metric
can't leave an alert that never fires."""
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest
import yaml

import harvest_exporter as hx
import helpers as h

PROM = h.ARK / "prometheus"


def tool(name):
    path = shutil.which(name)
    if not path:
        if os.environ.get("CI"):
            pytest.fail(f"{name} is not installed", pytrace=False)
        pytest.skip(f"{name} is not installed")
    return path


def rules():
    return [r for g in h.load_yaml(PROM / "harvest.rules.yml")["groups"] for r in g["rules"]]


def test_rules_load():
    out = subprocess.run([tool("promtool"), "check", "rules", str(PROM / "harvest.rules.yml")],
                         capture_output=True, text=True)
    assert out.returncode == 0, out.stdout + out.stderr


def test_rule_unit_tests_pass():
    out = subprocess.run([tool("promtool"), "test", "rules", "harvest.rules.test.yml"], cwd=PROM,
                         capture_output=True, text=True)
    assert out.returncode == 0, out.stdout + out.stderr


def test_every_alert_has_a_firing_test_and_a_label_set_the_route_reads():
    tests = h.load_yaml(PROM / "harvest.rules.test.yml")["tests"]
    fired = set()
    for t in tests:
        for case in t.get("alert_rule_test", []):
            if case.get("exp_alerts"):
                fired.add(case["alertname"])
    for r in rules():
        assert r["alert"] in fired, f"{r['alert']} has no test where it fires"
        assert r["labels"]["area"] == "harvest"
        assert r["labels"]["severity"] in ("critical", "warning")
        assert r["annotations"]["summary"]
    critical = {r["alert"] for r in rules() if r["labels"]["severity"] == "critical"}
    assert critical == {"HarvestLeak"}


METRIC = re.compile(r"\b(harvest_[a-z_]+)\b")


def metrics_in(text):
    return set(METRIC.findall(text))


def test_rules_and_dashboard_use_only_metrics_the_exporter_makes():
    rule_text = " ".join(r["expr"] for r in rules())
    dash_text = (h.ARK / "grafana" / "harvest-dashboard.json").read_text()
    used = metrics_in(rule_text) | metrics_in(dash_text)
    declared = set(hx.METRICS)
    assert used <= declared, used - declared
    assert used, "no metrics found"


def test_dashboard_panels_have_queries_and_unique_ids():
    d = json.loads((h.ARK / "grafana" / "harvest-dashboard.json").read_text())
    ids = [p["id"] for p in d["panels"]]
    assert len(ids) == len(set(ids))
    for p in d["panels"]:
        assert p["targets"] and all(t["expr"] for t in p["targets"]), p["title"]


@pytest.fixture(scope="module")
def am_config(tmp_path_factory):
    tmp = tmp_path_factory.mktemp("am")
    route = h.load_yaml(h.ARK / "alertmanager" / "harvest-route.yml")
    secrets = tmp / "secrets"
    secrets.mkdir()
    for f in ("pushover_user_key", "harvest_pushover_token"):
        (secrets / f).write_text("x\n")
    text = yaml.safe_dump({
        # Ark's own top route (the reef's) stays the default; Harvest's routes
        # sit first under it, as the file's comment says.
        "route": {"receiver": "reef-default", "routes": route["route"]["routes"]},
        "receivers": [{"name": "reef-default"}, *route["receivers"]],
    }).replace("/etc/alertmanager/secrets", str(secrets))
    (tmp / "alertmanager.yml").write_text(text)
    return tmp / "alertmanager.yml"


def test_alertmanager_config_is_valid(am_config):
    out = subprocess.run([tool("amtool"), "check-config", str(am_config)], capture_output=True, text=True)
    assert out.returncode == 0, out.stdout + out.stderr


@pytest.mark.parametrize("rule", rules(), ids=lambda r: r["alert"])
def test_each_alert_reaches_its_receiver(am_config, rule):
    labels = [f"alertname={rule['alert']}", *(f"{k}={v}" for k, v in rule["labels"].items()), "board=home-1"]
    out = subprocess.run([tool("amtool"), "config", "routes", "test", "--config.file", str(am_config), *labels],
                         capture_output=True, text=True)
    want = "harvest-critical" if rule["labels"]["severity"] == "critical" else "harvest-warning"
    assert out.stdout.strip() == want, out.stdout + out.stderr


def test_a_reef_alert_doesnt_go_to_harvest(am_config):
    out = subprocess.run([tool("amtool"), "config", "routes", "test", "--config.file", str(am_config),
                          "alertname=ReefTankHot", "severity=critical", "area=reef"], capture_output=True, text=True)
    assert out.stdout.strip() == "reef-default"
