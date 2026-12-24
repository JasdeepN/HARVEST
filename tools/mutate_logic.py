#!/usr/bin/env python3
"""Break the controller's watering logic, the sensor node's logic and the
radio message between them on purpose, one way at a time, and require the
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
NODES = "firmware/controller/components/harvest_logic/src/hv_nodes.c"
LINK = "firmware/components/hv_link/src/hv_link.c"
NODE = "firmware/node/components/harvest_node/src/hn_node.c"

# The suites that build each file. The node's end-to-end tests build the
# controller's logic too, so a controller break can be caught there as well.
SUITES = {NODE: ["firmware/node"]}
DEFAULT_SUITES = ["firmware/controller", "firmware/node"]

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
    ("node battery level wrong in status", JSON, 'return b == HV_BATT_CRITICAL ? "critical" : b == HV_BATT_LOW ? "low" : "ok";', 'return b == HV_BATT_CRITICAL ? "critical" : "ok";'),
    ("soak judged on a reading from before the dose", CTRL, "if (s->now_s >= z->until_s && readings_since_dose(c, s, i)) {", "if (s->now_s >= z->until_s) {"),
    ("unpaired node heard", NODES, "!(n->cfg[i].enabled && memcmp(n->cfg[i].mac, mac, 6) == 0)", "!(n->cfg[i].enabled)"),
    ("switched-off node still heard", NODES, "!(n->cfg[i].enabled && memcmp(n->cfg[i].mac, mac, 6) == 0)", "!(memcmp(n->cfg[i].mac, mac, 6) == 0)"),
    ("replayed report taken", NODES, "if (rt->heard && r.seq <= rt->last.seq) {", "if (rt->heard && r.seq < rt->last.seq) {"),
    ("wrong probe count taken", NODES, " || r.nprobes != n->cfg[i].nprobes) {", ") {"),
    ("unheard node reads as working", NODES, "*r = (hv_reading_t){.ok = false,", "*r = (hv_reading_t){.ok = true,"),
    ("probe the node flagged is trusted", NODES, "r->ok = (rt->last.ok_mask >> k) & 1;", "r->ok = true;"),
    ("node reading never ages", NODES, "r->age_s = now_s - rt->rx_s;", "r->age_s = 0;"),
    ("controller reboot trusts old node readings", NODES, "memset(n->rt, 0, sizeof n->rt);", "(void)0;"),
    ("two nodes feed one sensor slot", NODES, "si >= HV_SENSORS_MAX || fed[si] ||", "si >= HV_SENSORS_MAX ||"),
    ("node probe past the board's sensors", NODES, "bad = si >= board_sensors ||", "bad ="),
    ("two nodes with one MAC", NODES, "bad = n->cfg[j].enabled && memcmp(n->cfg[j].mac, c->mac, 6) == 0;", "bad = false;"),
    ("node's low battery flag ignored", NODES, "if ((r->flags & HV_LINK_F_BATT_LOW) ||", "if ("),
    ("trailing bytes accepted", LINK, "if (len != HV_LINK_HDR_LEN + 2u * np) {", "if (len < HV_LINK_HDR_LEN + 2u * np) {"),
    ("version not checked", LINK, "if (buf[2] != HV_LINK_VERSION) {", "if (false) {"),
    ("unknown flags accepted", LINK, "if ((buf[12] & ~HV_LINK_F_KNOWN) || !ok_mask_fits(buf[15], np)) {", "if (!ok_mask_fits(buf[15], np)) {"),
    ("byte order swapped", LINK, "p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);", "p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;"),
    ("node sends the mean, not the median", NODE, "p.raw = (uint16_t)(m % 2 ? v[m / 2] : (v[m / 2 - 1] + v[m / 2]) / 2);", "long t = 0; for (int i = 0; i < m; i++) t += v[i]; p.raw = (uint16_t)(t / m);"),
    ("noisy probe not flagged", NODE, " && p.spread <= cfg->max_spread;", ";"),
    ("unplugged probe not flagged", NODE, "p.ok = p.raw > cfg->rail_lo && p.raw < cfg->rail_hi &&", "p.ok ="),
    ("mostly failed reads trusted", NODE, "if (m == 0 || 2 * m < n) {", "if (m == 0) {"),
    ("probes left powered", NODE, "io->probes_power(io->ctx, false);", "(void)0;"),
    ("probes read before they warm up", NODE, "io->delay_ms(io->ctx, cfg->settle_ms);", "(void)0;"),
    ("sequence reused after a battery change", NODE, "rtc->saved_block = flash_block + 1;", "rtc->saved_block = flash_block;"),
    ("new block never written", NODE, "rtc->saved_block++;\n        rtc->block_unsaved = true;", "rtc->saved_block++;"),
    ("failed flash write not retried", NODE, "rtc->block_unsaved = false;\n    }\n}", "(void)0;\n    }\n    rtc->block_unsaved = false;\n}"),
    ("no channel search", NODE, "for (int k = 1; k < HN_CHANNEL_MAX; k++) {", "for (int k = 1; k < 1; k++) {"),
    ("found channel forgotten", NODE, "rtc->channel = ch;", "(void)ch;"),
    ("missed count wraps to 0", NODE, "} else if (rtc->missed < UINT8_MAX) {", "} else {"),
    ("missed count never resets", NODE, "rtc->missed = 0;\n        rtc->cold_boot = false;", "rtc->cold_boot = false;"),
    ("no backoff when the controller is gone", NODE, ": rtc->missed >= HN_MISSED_BACKOFF ? cfg->backoff_s : cfg->report_s;", ": cfg->report_s;"),
    ("critical battery doesn't latch", NODE, "} else if (mv >= cfg->batt_recover_mv) {", "} else {"),
    ("cold boot never reported", NODE, "if (rtc->cold_boot) {\n        r.flags |= HV_LINK_F_COLD_BOOT;", "if (false) {\n        r.flags |= HV_LINK_F_COLD_BOOT;"),
    ("failed battery read sent as a voltage", NODE, "r.battery_mv = (uint16_t)(mv < 0 ? 0 :", "r.battery_mv = (uint16_t)(mv < 0 ? 3700 :"),
    ("sleep ignores time awake", NODE, "return awake_s + 10 >= every ? 10 : every - awake_s;", "return every;"),
    ("report interval past the reading age limit", NODE, "c->report_s = (uint16_t)clampi(c->report_s, 30, 600);", "c->report_s = (uint16_t)clampi(c->report_s, 30, 3600);"),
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
            caught = False
            for suite in SUITES.get(rel, DEFAULT_SUITES):
                run = subprocess.run(["make", "-s", "test"], cwd=tree / suite, capture_output=True, text=True)
                if run.returncode != 0:
                    caught = True
                    break
            print(("caught   " if caught else "SURVIVED ") + what)
            if not caught:
                survived.append(what)
    print(f"{len(BREAKS) - len(survived)} of {len(BREAKS)} breaks caught")
    return 1 if survived else 0


if __name__ == "__main__":
    sys.exit(main())
