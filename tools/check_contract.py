#!/usr/bin/env python3
"""Check the MQTT contract.

1. Every schema in contract/schemas is a valid JSON Schema (draft 2020-12).
2. Every message in contract/examples/valid/<schema id>/ passes its schema.
3. Every message in contract/examples/invalid/<schema id>/ fails its schema.
4. With --firmware-payloads DIR: every file DIR/<schema id>__<case>.json,
   written by the firmware's own JSON code in the host tests, passes its
   schema, so the board and the contract can't drift apart.

An invalid example is a mistake the schema must keep catching, so a schema
edit that loosens a rule fails this check. Exits non-zero on any problem.
"""
import argparse
import json
import sys
from pathlib import Path

from jsonschema import Draft202012Validator, FormatChecker
from referencing import Registry, Resource

ROOT = Path(__file__).resolve().parent.parent / "contract"


def load_validators():
    schemas = {}
    for path in sorted((ROOT / "schemas").glob("*.schema.json")):
        schema = json.loads(path.read_text())
        sid = schema.get("$id")
        expected = path.name.removesuffix(".schema.json")
        if sid != expected:
            raise SystemExit(f"{path.name}: $id is {sid!r}, expected {expected!r}")
        Draft202012Validator.check_schema(schema)
        schemas[sid] = schema
    registry = Registry().with_resources((sid, Resource.from_contents(s)) for sid, s in schemas.items())
    return {
        sid: Draft202012Validator(s, registry=registry, format_checker=FormatChecker())
        for sid, s in schemas.items()
    }


def check_examples(validators, problems, counts):
    for kind in ("valid", "invalid"):
        base = ROOT / "examples" / kind
        for folder in sorted(p for p in base.iterdir() if p.is_dir()):
            validator = validators.get(folder.name)
            if validator is None:
                problems.append(f"examples/{kind}/{folder.name}: no schema with that $id")
                continue
            for path in sorted(folder.glob("*.json")):
                rel = path.relative_to(ROOT)
                errors = list(validator.iter_errors(json.loads(path.read_text())))
                counts[kind] += 1
                if kind == "valid" and errors:
                    problems.append(f"{rel}: should pass but fails: {errors[0].message}")
                if kind == "invalid" and not errors:
                    problems.append(f"{rel}: should fail but passes")

    for sid in validators:
        if not list((ROOT / "examples" / "valid" / sid).glob("*.json")):
            problems.append(f"schema {sid}: has no valid examples")
        if not list((ROOT / "examples" / "invalid" / sid).glob("*.json")):
            problems.append(f"schema {sid}: has no invalid examples, so nothing proves it rejects anything")


def check_payloads(validators, folder, problems, counts, expect):
    files = sorted(Path(folder).glob("*.json"))
    if not files:
        problems.append(f"{folder}: no firmware payloads to check")
    seen = set()
    for path in files:
        sid = path.name.split("__", 1)[0]
        validator = validators.get(sid)
        if validator is None:
            problems.append(f"{path.name}: no schema {sid!r}")
            continue
        seen.add(sid)
        try:
            msg = json.loads(path.read_text())
        except json.JSONDecodeError as e:
            problems.append(f"{path.name}: not valid JSON: {e}")
            continue
        errors = list(validator.iter_errors(msg))
        counts["firmware"] += 1
        if errors:
            problems.append(f"firmware {path.name}: fails {sid}: {errors[0].message} at {list(errors[0].absolute_path)}")
    for sid in expect:
        if files and sid not in seen:
            problems.append(f"firmware payloads include no {sid} message")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--firmware-payloads", metavar="DIR")
    ap.add_argument("--expect", metavar="SCHEMA", action="append",
                    help="a schema the payloads must include (repeatable); the controller's three by default")
    args = ap.parse_args()

    validators = load_validators()
    problems = []
    counts = {"valid": 0, "invalid": 0, "firmware": 0}
    check_examples(validators, problems, counts)
    if args.firmware_payloads:
        check_payloads(validators, args.firmware_payloads, problems, counts,
                       args.expect or ("harvest.status", "harvest.event", "reply"))

    for p in problems:
        print("FAIL", p)
    print(f"{len(validators)} schemas, {counts['valid']} valid and {counts['invalid']} invalid examples, "
          f"{counts['firmware']} firmware payloads, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
