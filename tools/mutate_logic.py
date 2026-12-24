#!/usr/bin/env python3
"""Break the watering logic on purpose, one way at a time, and require the
host tests to catch every break. A break that passes means a test is
missing, so this fails. Run from the repo root: python3 tools/mutate_logic.py
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CTRL = "firmware/controller/components/harvest_logic/src/hv_ctrl.c"
JSON = "firmware/controller/components/harvest_logic/src/hv_json.c"

# (what the break means, file, exact text, replacement)
BREAKS = [
    ("low reservoir ignored", CTRL, "s->res_low[c->cfg.zone[zone].reservoir] != HV_NO;", "false;"),
    ("unreadable float counts as full", CTRL, "s->res_low[c->cfg.zone[zone].reservoir] != HV_NO;", "s->res_low[c->cfg.zone[zone].reservoir] == HV_YES;"),
    ("leak doesn't latch", CTRL, "c->p.leak_latched = true;\n        for", "for"),
    ("leak lock clears while still wet", CTRL, "if (leak_locks && leak_now(s)) {", "if (false) {"),
    ("stop ignored", CTRL, "return c->p.leak_latched || c->p.stopped ||", "return c->p.leak_latched ||"),
    ("no soak after a dose", CTRL, "z->until_s = s->now_s + c->cfg.zone[i].soak_s;", "z->until_s = s->now_s;"),
    ("no-rise never locks", CTRL, "} else if (++c->p.no_rise_count[i] >= cfg->no_rise_limit) {", "} else if (++c->p.no_rise_count[i] >= 255) {"),
    ("a rise doesn't reset the count", CTRL, "c->p.no_rise_count[i] = 0;\n        } else", "(void)0;\n        } else"),
    ("manual doses count toward no-rise", CTRL, "if (!z->manual && z->before_pct >= 0", "if (z->before_pct >= 0"),
    ("daily dose cap ignored", CTRL, "return c->p.doses_today[i] < c->cfg.zone[i].max_doses_day &&", "return"),
    ("pump seconds cap ignored", CTRL, "&&\n           c->p.pump_s_today[i] + seconds <= HV_PUMP_S_DAY_MAX;", ";"),
    ("day never resets", CTRL, "    if (s->day != c->p.day) {\n        reset_day(c, s->day);", "    if (false) {\n        reset_day(c, s->day);"),
    ("supply limit ignored", CTRL, "pumps_running(c) < c->cfg.max_pumps_at_once", "true"),
    ("shared pump serves two zones", CTRL, "return hv_out_zone(c, c->cfg.zone[i].pump_out) < 0 &&", "return"),
    ("valve left closed", CTRL, "c->out[z->valve_out] = true;", "(void)0;"),
    ("failed sensor reads as dry", CTRL, "if (!r.ok || r.age_s > HV_READING_MAX_AGE_S", "if (r.age_s > HV_READING_MAX_AGE_S"),
    ("dry past the dry point is a fault", CTRL, "return pct < 0 ? 0 :", "return pct < 0 ? -1 :"),
    ("mean instead of median", CTRL, "return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;", "int t = 0; for (int k = 0; k < n; k++) t += v[k]; return t / n;"),
    ("locks lost on reboot", CTRL, "if (c->p.lock[i] != HV_LOCK_NONE) {\n            c->rt[i].state = HV_Z_LOCKED;", "if (false) {\n            c->rt[i].state = HV_Z_LOCKED;"),
    ("bad wiring left on", CTRL, "        if (!wired) {\n            z->enabled = false;", "        if (false) {\n            z->enabled = false;"),
    ("shared pump with no valve allowed", CTRL, "(z->valve_out < 0 || b->zone[j].valve_out < 0 || b->zone[j].reservoir != z->reservoir)", "(b->zone[j].reservoir != z->reservoir)"),
    ("shared pump across reservoirs allowed", CTRL, " || b->zone[j].reservoir != z->reservoir)", ")"),
    ("disabled zone keeps dosing", CTRL, "if (hv_zone_blocked(c, s, i) || (!c->cfg.zone[i].enabled && !z->manual)) {", "if (hv_zone_blocked(c, s, i)) {"),
    ("allowed hours ignored", CTRL, "!in_hours(z, s->hour) ||", ""),
    ("dose cap ignored on water now", CTRL, "if (seconds > HV_DOSE_S_MAX) {", "if (false) {"),
    ("stop waits for the next step", CTRL, "            end_dose(c, s, i, true);   /* now, not at the next step */", "            (void)0;"),
    ("wiring settable over MQTT", CTRL, "    } else {\n        return HV_R_BAD_ARGS;\n    }\n    return HV_OK;\n}\n\nhv_reason_t hv_cmd_set_name", "    } else if (strcmp(key, \"reservoir\") == 0) {\n        z->reservoir = (uint8_t)v;\n    } else {\n        return HV_R_BAD_ARGS;\n    }\n    return HV_OK;\n}\n\nhv_reason_t hv_cmd_set_name"),
    ("stale node readings trusted", CTRL, "!r.ok || r.age_s > HV_READING_MAX_AGE_S ||", "!r.ok ||"),
    ("disagreeing pair goes by the drier", CTRL, "c->cfg.zone[zone].disagree_pct ? v[1] : (v[0] + v[1]) / 2;", "c->cfg.zone[zone].disagree_pct ? v[0] : (v[0] + v[1]) / 2;"),
    ("disagreement never reported", CTRL, "return v[n - 1] - v[0] > c->cfg.zone[zone].disagree_pct;", "return false;"),
    ("temperature correction backwards", CTRL, "raw -= (int64_t)cal->temp_coeff", "raw += (int64_t)cal->temp_coeff"),
    ("unknown temperature used as 0 C", CTRL, "if (cal->temp_coeff != 0 && r.temp_c10 != HV_TEMP_UNKNOWN) {", "if (cal->temp_coeff != 0) {"),
    ("name not sanitized", JSON, "char ch = (*p >= 0x20 && *p < 0x7f && *p != '\"' && *p != '\\\\') ? *p : '_';", "char ch = *p;"),
    ("missing air sent as a number", JSON, "if (isnan(v)) {", "if (0) {"),
    ("output list shows nothing", JSON, "if (c->out[ch]) {", "if (0) {"),
]


def main():
    survived = []
    for what, rel, old, new in BREAKS:
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp) / "repo"
            shutil.copytree(ROOT, tree, ignore=shutil.ignore_patterns(".git", "build"))
            path = tree / rel
            text = path.read_text()
            if text.count(old) != 1:
                print(f"SETUP {what}: the text to break is found {text.count(old)} times, expected 1")
                survived.append(what)
                continue
            path.write_text(text.replace(old, new))
            run = subprocess.run(["make", "-s", "test"], cwd=tree / "firmware/controller",
                                 capture_output=True, text=True)
            caught = run.returncode != 0
            print(("caught   " if caught else "SURVIVED ") + what)
            if not caught:
                survived.append(what)
    print(f"{len(BREAKS) - len(survived)} of {len(BREAKS)} breaks caught")
    return 1 if survived else 0


if __name__ == "__main__":
    sys.exit(main())
