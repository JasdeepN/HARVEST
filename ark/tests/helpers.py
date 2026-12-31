"""Shared by the Ark tests: paths, the contract, Home Assistant YAML and a
template renderer that behaves like Home Assistant's for what the package
uses (value, value_json, now(), round, int, tojson; None renders as "None",
which Home Assistant's MQTT sensors read as unknown)."""
import datetime as dt
import json
import os
from pathlib import Path

import jinja2
import yaml
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parents[2]
ARK = ROOT / "ark"
CONTRACT = ROOT / "contract"
HA = ARK / "homeassistant"
PAYLOADS = Path(os.environ.get("HARVEST_PAYLOADS", ROOT / "firmware/controller/build-host/payloads"))
GATEWAY_PAYLOADS = Path(os.environ.get("HARVEST_GATEWAY_PAYLOADS", ROOT / "firmware/gateway/build-host/payloads"))


def schema(sid):
    return json.loads((CONTRACT / "schemas" / f"{sid}.schema.json").read_text())


def validator(sid):
    return Draft202012Validator(schema(sid))


def examples(kind, sid):
    return [(p.name, json.loads(p.read_text())) for p in sorted((CONTRACT / "examples" / kind / sid).glob("*.json"))]


def firmware_payloads(prefix):
    folder, make = (GATEWAY_PAYLOADS, "firmware/gateway") if prefix.startswith("harvest.readings") else (PAYLOADS, "firmware/controller")
    files = sorted(folder.glob(f"{prefix}*.json"))
    if not files:
        raise RuntimeError(f"no firmware payloads in {folder}: run make -C {make} test first")
    return [(p.name, json.loads(p.read_text())) for p in files]


def load_yaml(path):
    return yaml.safe_load(Path(path).read_text())


class Hass:
    def __init__(self, now=dt.datetime(2026, 12, 24, 12, 0, 0)):
        self.env = jinja2.Environment(undefined=jinja2.StrictUndefined)
        self.env.filters["int"] = lambda v, default=None: int(float(v))
        self.env.filters["tojson"] = lambda v: json.dumps(v)
        # Home Assistant's own bool filter
        self.env.filters["bool"] = lambda v, default=None: v if isinstance(v, bool) else str(v).lower() in (
            "true", "on", "yes", "1")
        self.env.globals["now"] = lambda: now

    def render(self, template, **variables):
        return self.env.from_string(str(template)).render(**variables).strip()
