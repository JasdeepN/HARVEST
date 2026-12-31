#!/usr/bin/env python3
"""Break Ark's side on purpose, one way at a time, and require ark/tests to
catch every break: the exporter, the Home Assistant package (regenerated
from the broken generator, so the up-to-date check alone can't catch it),
the alert rules, the Alertmanager route and the broker's access list.

Run from the repo root after `make -C firmware/controller test` and
`make -C firmware/gateway test`, which write the board statuses and gateway
readings the tests read: python3 tools/mutate_ark.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXP = "ark/harvest-exporter/harvest_exporter.py"
GEN = "ark/homeassistant/make_package.py"
RULES = "ark/prometheus/harvest.rules.yml"
ROUTE = "ark/alertmanager/harvest-route.yml"
ACL = "ark/mosquitto/harvest.acl"

T_EXP, T_HA, T_AL, T_MQ, T_HA2 = (f"ark/tests/{t}" for t in
                                  ("test_exporter.py", "test_homeassistant.py", "test_alerts.py", "test_mosquitto.py",
                                   "test_homeassistant_areas.py"))

# (what the break means, file, exact text, replacement, tests to run)
BREAKS = [
    ("bad messages accepted", EXP, "            if errors:\n", "            if False:\n", [T_EXP]),
    ("another board's status accepted", EXP, 'msg["board"] != board', "False", [T_EXP]),
    ("readings never go stale", EXP, "if now - received <= self.stale_s:", "if True:", [T_EXP]),
    ("null moisture reported as 0", EXP, '_put(out, "harvest_zone_moisture_percent", z["moisture_pct"], **lab)',
     '_put(out, "harvest_zone_moisture_percent", z["moisture_pct"] or 0, **lab)', [T_EXP]),
    ("unreadable float reported as ok", EXP, '"unknown" if r["low"] is None', '"ok" if r["low"] is None', [T_EXP]),
    ("offline reads as online", EXP, '1.0 if text == "online" else 0.0', "1.0", [T_EXP]),
    ("dose seconds not added up", EXP, '"manual": "true" if e["manual"] else "false"}, e["s"])',
     '"manual": "true" if e["manual"] else "false"})', [T_EXP]),
    ("locks not reported", EXP, '            _put(out, "harvest_zone_locked", 1, reason=z["lock"], **lab)', "            pass", [T_EXP]),
    ("battery in millivolts", EXP, '"harvest_node_battery_volts", n["battery_mv"] / 1000.0', '"harvest_node_battery_volts", n["battery_mv"]', [T_EXP]),
    ("gateway battery in millivolts", EXP, '"harvest_gateway_node_battery_volts", n["battery_mv"] / 1000.0', '"harvest_gateway_node_battery_volts", n["battery_mv"]', [T_EXP]),
    ("switch sends on for off", GEN, "{{ 1 if value == \\'ON\\' else 0 }}", "1", [T_HA]),
    ("switch commands the wrong zone", GEN, '"cmd":"set","args":{"zone":%d,"key":"on"', '"cmd":"set","args":{"zone":%d+1,"key":"on"', [T_HA]),
    ("command without a version", GEN, "return '{\"v\":1,\"id\":\"' + CMD_ID", "return '{\"id\":\"' + CMD_ID", [T_HA]),
    ("dose number allows past the board's cap", GEN, "min=1, max=120, step=1, unit_of_measurement=\"s\"", "min=1, max=900, step=1, unit_of_measurement=\"s\"", [T_HA]),
    ("calibrate sends a wiring key", GEN, '"cmd":"calibrate","args":{"sensor"', '"cmd":"calibrate","args":{"reservoir":1,"sensor"', [T_HA]),
    ("unreadable float shows as fine", GEN, "'OFF' if value_json.reservoirs[%d].low == false else 'ON'", "'ON' if value_json.reservoirs[%d].low else 'OFF'", [T_HA]),
    ("null moisture shows as 0", GEN, '"{{ value_json.zones[%d].moisture_pct }}" % i', '"{{ value_json.zones[%d].moisture_pct or 0 }}" % i', [T_HA]),
    ("probes read off by one", GEN, '"{{ value_json.sensors[%d].pct }}" % k', '"{{ value_json.sensors[%d].pct }}" % (k + 1)', [T_HA]),
    ("success replies notify too", GEN, "{{ trigger.payload_json.ok == false }}", "{{ true }}", [T_HA]),
    ("dashboard names an entity that isn't made", GEN, 'f"sensor.{base}_doses_today", f"binary_sensor.{base}_locked",',
     'f"sensor.{base}_doses_today", f"binary_sensor.{base}_lock",', [T_HA]),
    ("leak alert never fires", RULES, "harvest_leak == 1 or harvest_leak_latched == 1", "harvest_leak == 2", [T_AL]),
    ("leak only a warning", RULES, "severity: critical", "severity: warning", [T_AL]),
    ("alert on a metric the exporter doesn't make", RULES, "harvest_node_battery_level", "harvest_node_battery_state", [T_AL]),
    ("leak not paged urgently", ROUTE, "matchers: ['area=\"harvest\"', 'severity=\"critical\"']",
     "matchers: ['area=\"harvest\"', 'severity=\"page\"']", [T_AL]),
    ("harvest catches the reef's alerts", ROUTE, "    - matchers: ['area=\"harvest\"']\n", "    - matchers: []\n", [T_AL]),
    ("board can command itself", ACL, "user home-1\n", "user home-1\ntopic write harvest/home-1/cmd\n", [T_MQ]),
    ("board can pose as another", ACL, "user home-1\n", "user home-1\ntopic write harvest/+/status\n", [T_MQ]),
    ("Home Assistant can fake a status", ACL, "user homeassistant\n", "user homeassistant\ntopic write harvest/#\n", [T_MQ]),
    ("exporter can command", ACL, "user harvest-exporter\n", "user harvest-exporter\ntopic write harvest/+/cmd\n", [T_MQ]),
    ("gateway readings ignored", EXP, "self.status[board] = (now, readings_samples(board, msg))", "self.status[board] = (now, {})", [T_EXP]),
    ("a gateway counts as silent", EXP, 'if kind in ("status", "readings"):\n                self.last_seen', 'if kind == "status":\n                self.last_seen', [T_EXP]),
    ("another gateway's readings accepted", EXP, 'kind in ("status", "readings", "climate") and msg["board"] != board', 'kind == "status" and msg["board"] != board', [T_EXP]),
    ("gateway probe loses its plant label", EXP, '"sensor": "" if p["sensor"] is None else p["sensor"]', '"sensor": ""', [T_EXP]),
    ("gateway readings mixed into the controller's", EXP, '"harvest_gateway_node_heard", n["heard"]', '"harvest_node_heard", n["heard"]', [T_EXP]),
    ("gateway probe problem inverted", GEN, "\"{{ 'OFF' if %s.ok else 'ON' }}\" % pr", "\"{{ 'ON' if %s.ok else 'OFF' }}\" % pr", [T_HA]),
    ("gateway probes named after the wrong probe", GEN, "z['sensors'].index(sensor) + 1", "z['sensors'].index(sensor)", [T_HA]),
    ("gateway shows 0 V for a node it hasn't heard", GEN, 'else None }}" % (nd, nd),', 'else 0 }}" % (nd, nd),', [T_HA]),
    ("gateway never warns of a node it never heard", RULES, "expr: harvest_gateway_node_heard == 0 or ", "expr: ", [T_AL]),
    ("one low battery alerted twice", RULES, "max by (name, level) (harvest_node_battery_level", "(harvest_node_battery_level", [T_AL]),
    ("gateway can pose as a controller", ACL, "user home-gw\n", "user home-gw\ntopic write harvest/home-gw/status\n", [T_MQ]),
    ("exporter can't read the gateway", ACL, "topic read harvest/+/readings\n", "", [T_MQ]),
    # grow areas and plants
    ("climate never goes stale", EXP, "if received >= now - self.stale_s:", "if True:", [T_EXP]),
    ("another board's climate accepted", EXP, 'kind in ("status", "readings", "climate") and msg["board"] != board',
     'kind in ("status", "readings") and msg["board"] != board', [T_EXP]),
    ("dry-back per minute, not per hour", EXP, "((r.pending_start - r.last_after[0]) / 3600)",
     "((r.pending_start - r.last_after[0]) / 60)", [T_EXP]),
    ("plain water counted as a feed", EXP, 'if tank and tank["nutrients"]:', "if tank:", [T_EXP]),
    ("a hand feed never counts", EXP, 'fed.append((plant["last_feed"]["at"], plant["last_feed"]["ec"], "hand"))', "pass",
     [T_EXP]),
    ("bigger-pot hint with the limit off", EXP, "limit > 0 and per_day > limit", "per_day > limit", [T_EXP]),
    ("plant records lost on restart", EXP, "self.records[(b, z)] = PlantRecord.from_json(r)", "pass", [T_EXP]),
    ("area numbers sent in the wrong units", GEN, '"key":"%s","value":{{ (value | float * %s) | round | int }}}\'\n                                     % (n, key, per)),\n                min=lo, max=hi, step=step, unit_of_measurement=unit',
     '"key":"%s","value":{{ value | int }}}\'\n                                     % (n, key)),\n                min=lo, max=hi, step=step, unit_of_measurement=unit', [T_HA2]),
    ("outlet setpoints sent in the wrong units", GEN, '"cmd":"outlet_set","args":{"outlet":%d,"key":"%s","value":{{ (value | float * %s) | round | int }}}\'\n                                     % (n, key, per)),',
     '"cmd":"outlet_set","args":{"outlet":%d,"key":"%s","value":{{ value | int }}}\'\n                                     % (n, key)),', [T_HA2]),
    ("every outlet reads the first", GEN, 'oj = f"value_json.outlets[{k}]"', 'oj = "value_json.outlets[0]"', [T_HA2]),
    ("an outlet under the wrong area", GEN, '"via_device": f"harvest_{b}_area_{o[\'area\']}"', '"via_device": f"harvest_{b}_area_1"', [T_HA2]),
    ("an outlet's alarm never shows", GEN, "\"{{ 'ON' if %s.alarms else 'OFF' }}\" % oj", "\"{{ 'OFF' }}\"", [T_HA2]),
    ("an outlet's settings left off the page", GEN, "        for n, o in mine:\n            ob = ", "        for n, o in mine[:1]:\n            ob = ", [T_HA2]),
    ("an outlet's alarm read backwards", EXP, '"harvest_outlet_alarm", al in o["alarms"]', '"harvest_outlet_alarm", al not in o["alarms"]', [T_EXP]),
    ("an outlet's night setpoint never shown", EXP, '(st["day_set"] if day else st["night_set"]) / 10', 'st["day_set"] / 10', [T_EXP]),
    ("an outlet labelled with the wrong area", EXP, 'a, alab = areas.get(o["area"], ', 'a, alab = areas.get(1, ', [T_EXP]),
    ("feed days sent as a fraction", GEN, 'k in ("dry_alert_pct", "feed_every_days")', "False", [T_HA2]),
    ("a never-filled reservoir sent as filled in 1970", GEN, "| int >= 1735689600 }}\" % base}],", "| int >= 0 }}\" % base}],",
     [T_HA2]),
    ("feed note sent with quotes", GEN, r"| regex_replace('[^ -!#-\\\\[\\\\]-~]', '') ", "", [T_HA2]),
    ("an area too hot at a fixed number", RULES,
     "harvest_area_temperature_celsius >= harvest_area_max_temperature_celsius", "harvest_area_temperature_celsius >= 32",
     [T_AL]),
    ("feed due by a fixed week", RULES, """harvest_plant_setting{setting="feed_every_days"} * 86400""", "7 * 86400", [T_AL]),
    ("rule values sent unscaled", GEN, "'value': (c[3] | float * scale[c[0]]) | round | int, ", "'value': c[3] | int, ", [T_HA2]),
    ("an on/off condition sent with a band", GEN, "'band': 0 if c[2] == 'is' else (c[4] | float * scale[c[0]]) | round | int}",
     "'band': (c[4] | float * scale[c[0]]) | round | int}", [T_HA2]),
    ("an unused condition sent anyway", GEN, "{% if c[0] in scale %}", "{% if true %}", [T_HA2]),
    ("the rules card names the wrong outlet", GEN, '"**{{ outs[x.outlet - 1] if x.outlet', '"**{{ outs[x.outlet] if x.outlet', [T_HA2]),
    ("the night VPD target shown by day", EXP, '(st["vpd_day_x100"] if a["day"] else st["vpd_night_x100"]) / 100', 'st["vpd_night_x100"] / 100', [T_EXP]),
    ("a rule's outlet mislabelled", EXP, 'outlet_name=names.get(r["outlet"], str(r["outlet"]))', 'outlet_name=str(r["outlet"])', [T_EXP]),
    ("an outlet's no-power alarm never alerts", RULES, 'expr: harvest_outlet_alarm{alarm="no_power"} == 1', 'expr: harvest_outlet_alarm{alarm="no_power"} == 2', [T_AL]),
    ("an outlet's alarms mixed up", RULES, 'expr: harvest_outlet_alarm{alarm="on_too_long"} == 1', 'expr: harvest_outlet_alarm == 1', [T_AL]),
    ("board can't send its climate", ACL, "topic write harvest/home-1/climate\n", "", [T_MQ]),
    ("the exporter may write anything", ACL, "topic write harvest/+/plantstats/+", "topic write harvest/#", [T_MQ]),
]


def main():
    env = dict(os.environ, HARVEST_PAYLOADS=str(ROOT / "firmware/controller/build-host/payloads"),
               HARVEST_GATEWAY_PAYLOADS=str(ROOT / "firmware/gateway/build-host/payloads"),
               PYTHONDONTWRITEBYTECODE="1")
    if not any(Path(env["HARVEST_PAYLOADS"]).glob("harvest.status__ark_*.json")):
        sys.exit("run make -C firmware/controller test first")
    if not any(Path(env["HARVEST_GATEWAY_PAYLOADS"]).glob("harvest.readings__ark_*.json")):
        sys.exit("run make -C firmware/gateway test first")
    missed = []
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp) / "repo"
        shutil.copytree(ROOT, work, ignore=shutil.ignore_patterns(".git", "build", "build-host", "managed_components",
                                                                    "__pycache__", ".pytest_cache"))
        clean = subprocess.run([sys.executable, "-m", "pytest", "-q", "-p", "no:cacheprovider", "ark/tests"],
                               cwd=work, env=env, capture_output=True, text=True)
        if clean.returncode != 0:
            sys.exit("ark/tests fail before any break:\n" + clean.stdout[-3000:])
        for what, rel, old, new, tests in BREAKS:
            path = work / rel
            original = path.read_text()
            if original.count(old) != 1:
                sys.exit(f"break '{what}': text found {original.count(old)} times in {rel}")
            pkgs = {p: p.read_text() for p in (work / "ark/homeassistant").rglob("*.yaml")}
            path.write_text(original.replace(old, new))
            try:
                if rel == GEN:
                    subprocess.run([sys.executable, GEN], cwd=work, env=env, check=True, capture_output=True)
                r = subprocess.run([sys.executable, "-m", "pytest", "-q", "-x", "-p", "no:cacheprovider", *tests],
                                   cwd=work, env=env, capture_output=True, text=True)
            finally:
                path.write_text(original)
                for p, text in pkgs.items():
                    p.write_text(text)
            caught = r.returncode != 0
            print(f"{'caught' if caught else 'MISSED'}: {what}")
            if not caught:
                missed.append(what)
    print(f"{len(BREAKS) - len(missed)} of {len(BREAKS)} breaks caught")
    sys.exit(1 if missed else 0)


if __name__ == "__main__":
    main()
