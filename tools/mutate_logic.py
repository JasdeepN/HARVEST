#!/usr/bin/env python3
"""Break the controller's watering logic, the sensor node's logic, the sensor
gateway's logic and the radio message between them on purpose, one way at a time, and require the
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
GW = "firmware/gateway/components/harvest_gateway/src/gw.c"
APP = "firmware/controller/components/harvest_app/src/"
JR, CMD, WIRING, STORE, IO = (APP + f for f in ("hv_jr.c", "hv_cmd.c", "hv_wiring.c", "hv_store.c", "hv_io.c"))
CLIM = "firmware/controller/components/harvest_logic/src/hv_climate.c"
PLUGS = APP + "hv_plugs.c"

# The suites that build each file. The node's end-to-end tests build the
# controller's logic too, so a controller break can be caught there as well.
SUITES = {NODE: ["firmware/node"], GW: ["firmware/gateway"],
          **{f: ["firmware/controller"] for f in (JR, CMD, WIRING, STORE, IO, CLIM, PLUGS)}}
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
    ("found channel forgotten", NODE, "rtc->channel[p] = ch;", "(void)ch;"),
    ("missed count wraps to 0", NODE, "} else if (rtc->missed[p] < UINT8_MAX) {", "} else {"),
    ("missed count never resets", NODE, "rtc->missed[p] = 0;\n            rtc->cold_boot[p] = false;", "rtc->cold_boot[p] = false;"),
    ("no backoff when every peer is gone", NODE, ": all_missing ? cfg->backoff_s : cfg->report_s;", ": cfg->report_s;"),
    ("backs off when only one peer is gone", NODE, "all_missing = all_missing && rtc->missed[p] >= HN_MISSED_BACKOFF;", "all_missing = rtc->missed[p] >= HN_MISSED_BACKOFF;"),
    ("the gateway never gets a report", NODE, "for (int p = 0; p < cfg->npeers; p++) {", "for (int p = 0; p < 1; p++) {"),
    ("one peer's misses reported to the other", NODE, "r.missed = rtc->missed[p];", "r.missed = rtc->missed[0];"),
    ("one peer's report clears the other's cold boot", NODE, "            rtc->cold_boot[p] = false;\n            hint", "            rtc->cold_boot[0] = rtc->cold_boot[1] = false;\n            hint"),
    ("the other peer's channel never tried first", NODE, "if (hint >= HN_CHANNEL_MIN && hint != own) {", "if (false) {"),
    ("critical battery doesn't latch", NODE, "} else if (mv >= cfg->batt_recover_mv) {", "} else {"),
    ("cold boot never reported", NODE, "(rtc->cold_boot[p] ? HV_LINK_F_COLD_BOOT : 0)", "0"),
    ("failed battery read sent as a voltage", NODE, "r.battery_mv = (uint16_t)(mv < 0 ? 0 :", "r.battery_mv = (uint16_t)(mv < 0 ? 3700 :"),
    ("sleep ignores time awake", NODE, "return awake_s + 10 >= every ? 10 : every - awake_s;", "return every;"),
    ("report interval past the reading age limit", NODE, "c->report_s = (uint16_t)clampi(c->report_s, 30, 600);", "c->report_s = (uint16_t)clampi(c->report_s, 30, 3600);"),
    ("gateway shows a stale reading as ok", GW, "bool fresh = rt->heard && age <= HV_READING_MAX_AGE_S;", "bool fresh = rt->heard;"),
    ("gateway shows a flagged probe as ok", GW, "bool ok = fresh && ((rt->last.ok_mask >> k) & 1);", "bool ok = fresh;"),
    ("gateway sends 0 for a node it hasn't heard", GW, "        if (rt->heard) {\n            put(&o, \"\\\"age_s", "        if (true) {\n            put(&o, \"\\\"age_s"),
    ("gateway sensor labels off by one", GW, 'put(&o, "%d", c->sensor[k] + 1);', 'put(&o, "%d", c->sensor[k]);'),
    ("gateway loses the minus on a frozen pot", GW, 't < 0 ? "-" : ""', '""'),
    ("gateway pairs a new node without a key", GW, "if (j == w->nnodes || strlen(w->key[j]) != GW_KEY_LEN) {", "if (false) {"),
    ("gateway takes a MAC twice", GW, "if (!chk.cfg[i].enabled) {", "if (false) {"),
    ("gateway takes an all-zero MAC", GW, "    return any;\n}", "    return true;\n}"),
    ("gateway forgets keys over a restart", GW, 'if (keys) put(&o, "\\"key\\":\\"%s\\",", w->key[i]);', "(void)0;"),
    ("gateway holds a report back for 30 s", GW, "return taken ||", "return"),
    ("gateway's first readings wait 30 s", GW, "!published_before ||", ""),
    ("output fault stop reported as a command", CTRL, "stop_all(c, s, HV_STOP_BY_OUTPUT_FAULT);", "stop_all(c, s, HV_STOP_BY_COMMAND);"),
    ("duplicate JSON keys accepted", JR, "if (same_key(p, j, k)) return false;", "(void)0;"),
    ("text after the JSON accepted", JR, "return p.at == len ? p.n : -1;", "return p.n;"),
    ("no nesting limit", JR, "if (depth >= HV_JR_DEPTH_MAX) return false;", ""),
    ("a fraction read as a whole number", JR, "if (s[i] < '0' || s[i] > '9') return false;   /* a fraction or exponent */", "if (s[i] < '0' || s[i] > '9') break;"),
    ("a string copied past its buffer", JR, "if (t < 0 || tok[t].type != HV_JR_STR || tok[t].len + 1u > cap) return false;", "if (t < 0 || tok[t].type != HV_JR_STR) return false;"),
    ("escaped strings taken as plain", JR, "if (memchr(text + tok[t].start, '\\\\', tok[t].len)) return false;", "(void)0;"),
    ("extra command arguments allowed", CMD, "if (!hv_jr_keys_only(p, t, args, k) || !zone_arg(p, t, args, c, &zone) ||\n            !hv_jr_str(p, t, hv_jr_get(p, t, args, \"key\"), key, sizeof key) ||", "if (!zone_arg(p, t, args, c, &zone) ||\n            !hv_jr_str(p, t, hv_jr_get(p, t, args, \"key\"), key, sizeof key) ||"),
    ("stop with arguments accepted", CMD, "if (args >= 0) return HV_R_BAD_ARGS;", "(void)args;"),
    ("command version not checked", CMD, "&v) || v != 1) return HV_R_BAD_ARGS;", "&v)) return HV_R_BAD_ARGS;"),
    ("a bad id still answered", CMD, "        !id_ok(id)) {", "        false) {"),
    ("a changed setting not saved", CMD, "hv_reason_t r = hv_cmd_set(c, zone, key, val);\n        res->cfg_changed = r == HV_OK;", "hv_reason_t r = hv_cmd_set(c, zone, key, val);\n        res->cfg_changed = false;"),
    ("new zones start on", WIRING, "z.enabled = false;\n    z.valve_out = -1;", "z.enabled = true;\n    z.valve_out = -1;"),
    ("calibration kept across a sensor type change", WIRING, "bool same = k < old_sensors && keep.type == sc->type;", "bool same = k < old_sensors;"),
    ("clashing zone wiring accepted", WIRING, "if (!trial.zone[i].enabled) {", "if (false) {"),
    ("clashing node wiring accepted", WIRING, "if (!nodes.cfg[i].enabled) {", "if (false) {"),
    ("new node accepted without a key", WIRING, "if (j == old_nnodes) {", "if (false) {"),
    ("board name with a slash accepted", WIRING, "c == '-' || c == '_')) {", "c == '-' || c == '_' || c == '/')) {"),
    ("flash blob CRC not checked", STORE, " || get32(blob + 12 + size) != hv_crc32(blob, 12 + size)) return false;", ") return false;"),
    ("flash layout version not checked", STORE, "(blob[6] | (blob[7] << 8)) != HV_STORE_VERSION", "false"),
    ("input trusted before it settles", IO, "return !d->known ? HV_UNKNOWN :", "return"),
    ("input bounce passes through", IO, "if (d->same >= HV_DEBOUNCE) {", "if (d->same >= 1) {"),
    ("channels land on the wrong port", IO, "int exp = n / 16, port = (n % 16) / 8;", "int exp = n / 16, port = 0;"),
    ("output fault never resets the expanders", IO, "if (b->fails >= (any_on ? 2 : 5)) {", "if (b->fails >= 255) {"),
    ("output fault waits as long with a pump on", IO, "if (b->fails >= (any_on ? 2 : 5)) {", "if (b->fails >= (any_on ? 5 : 5)) {"),
    ("a good write doesn't clear the fault count", IO, "b->fails = 0;\n        return HV_OUTBUS_OK;", "return HV_OUTBUS_OK;"),
    ("air sensor CRC not checked", IO, "if (hv_sensirion_crc(w, 2) != w[2]) return false;", "(void)0;"),
    ("humidity not clamped", IO, "float hv_sht4x_rh_pct(uint16_t raw) { return clamp_pct(-6.0f + 125.0f * (float)raw / 65535.0f); }", "float hv_sht4x_rh_pct(uint16_t raw) { return -6.0f + 125.0f * (float)raw / 65535.0f; }"),
    ("hour used before the clock is set", IO, "if (utc_s < HV_CLOCK_VALID_AFTER) {", "if (false) {"),
    # grow-area climate and smart plugs
    ("heater keeps heating when too hot", CLIM, "        if (hot) return (want_t){false, HV_WHY_TOO_HOT, -1};\n        break;\n    case HV_ROLE_HUMIDIFIER:", "        break;\n    case HV_ROLE_HUMIDIFIER:"),
    ("humidifier keeps misting when too humid", CLIM, "        if (humid) return (want_t){false, HV_WHY_TOO_HUMID, -1};\n        break;\n    case HV_ROLE_AC:", "        break;\n    case HV_ROLE_AC:"),
    ("heater left on with no air reading", CLIM, "    case HV_ROLE_HEATER:\n        if (!ok) return (want_t){false, HV_WHY_NO_AIR, -1};", "    case HV_ROLE_HEATER:"),
    ("stale air reading trusted", CLIM, "art->air_ok = air->ok && air->age_s <= HV_AIR_MAX_AGE_S;", "art->air_ok = air->ok;"),
    ("leak ignored by the humidifier", CLIM, "        if (s->leak) return (want_t){false, HV_WHY_LEAK, -1};\n        if (s->stopped) return (want_t){false, HV_WHY_STOPPED, -1};\n        if (humid)", "        if (s->stopped) return (want_t){false, HV_WHY_STOPPED, -1};\n        if (humid)"),
    ("safety skipped by hand mode", CLIM, "    if (o->mode == HV_MODE_ON) return (want_t){true, HV_WHY_HAND, -1};\n    if (o->mode == HV_MODE_OFF) return (want_t){false, HV_WHY_HAND, -1};\n\n    for (int k = 0;", "    for (int k = 0;"),
    ("hand mode put first", CLIM, "    /* Safety first: these hold in every mode. */\n", "    if (o->mode == HV_MODE_ON) return (want_t){true, HV_WHY_HAND, -1};\n"),
    ("heater starts while an AC is still on", CLIM, " || any_on(c, area, HV_ROLE_AC, w, false)", ""),
    ("only the first AC counts", CLIM, "if (c->cfg.outlet[j].area == area && c->cfg.outlet[j].role == role && (wanted ? w[j].on : c->rt[j].on)) {\n            return true;\n        }", "if (c->cfg.outlet[j].area == area && c->cfg.outlet[j].role == role) return wanted ? w[j].on : c->rt[j].on;"),
    ("AC starts while a heater is on", CLIM, "((role == HV_ROLE_AC && any_on(c, area, HV_ROLE_HEATER, w, false)) ||", "((false) ||"),
    ("interlock across areas", CLIM, "        if (c->cfg.outlet[j].area == area && c->cfg.outlet[j].role == role &&", "        if ((void)area, c->cfg.outlet[j].role == role &&"),
    ("compressor restarts at once", CLIM, "    if (turn_on && held < min_off_s(role)) {", "    if (false && held < min_off_s(role)) {"),
    ("safety waits out the minimum on time", CLIM, "if (turn_off && !urgent_off(w.why) && held < min_on_s(role)) {", "if (turn_off && (urgent_off(w.why) || true) && held < min_on_s(role)) {"),
    ("lights on without a clock", CLIM, "        if (no_clock) return (want_t){false, HV_WHY_NO_CLOCK, -1};\n", "        (void)no_clock;\n"),
    ("lights cut spares the other roles", CLIM, "    if (art->heat_cut && !cooling) return (want_t){false, HV_WHY_TOO_HOT, -1};", "    if (art->heat_cut && !cooling && o->role == HV_ROLE_LIGHT) return (want_t){false, HV_WHY_TOO_HOT, -1};"),
    ("lights never cut for heat", CLIM, "} else if (art->air_ok && air->temp_c10 >= ac->lights_cut_c10 && !art->heat_cut) {", "} else if (false) {"),
    ("lights back on before the hold ends", CLIM, " &&\n                   s->now_s - art->heat_cut_s >= HV_LIGHTS_CUT_HOLD_S", ""),
    ("schedule across midnight wrong", CLIM, "int since_on = (minute - a->light_on_min + 1440) % 1440;", "int since_on = minute - a->light_on_min;"),
    ("night uses the day setpoint", CLIM, "int32_t set = art->day ? o->day_set : o->night_set;", "int32_t set = o->day_set;"),
    ("no dead band on the heater", CLIM, "return (want_t){band(now_on, value, set - o->band, set, false), HV_WHY_TARGET, -1};", "return (want_t){band(now_on, value, set, set, false), HV_WHY_TARGET, -1};"),
    ("exhaust ignores its reading", CLIM, "    int32_t value = o->reading == HV_READ_RH ? air->rh_x10 : o->reading == HV_READ_CO2 ? air->co2_x10 : air->temp_c10;", "    int32_t value = air->temp_c10;"),
    ("exhaust runs on a missing CO2 reading", CLIM, "bool have = !(o->reading == HV_READ_CO2 && air->co2_x10 < 0);", "bool have = true;"),
    ("an area switched off still runs", CLIM, "    if (o->area >= c->cfg.nareas || !a->enabled) return (want_t){false, HV_WHY_AREA_OFF, -1};", "    if (o->area >= c->cfg.nareas) return (want_t){false, HV_WHY_AREA_OFF, -1};"),
    ("a heater set into the too-hot limit", CLIM, "    if (!outlet_ok(&t) || (t.mode != HV_MODE_OFF && !outlet_fits(&t, a))) return HV_R_OVER_LIMIT;", "    if (!outlet_ok(&t)) return HV_R_OVER_LIMIT;"),
    ("an area limit moved under a running heater", CLIM, "    if (!area_ok(&t) || !area_outlets_fit(&c->cfg, area, &t)) return HV_R_OVER_LIMIT;", "    if (!area_ok(&t) || (false && !area_outlets_fit(&c->cfg, area, &t))) return HV_R_OVER_LIMIT;"),
    ("contradicting settings from flash left on", CLIM, "        if (cfg->nareas && !outlet_fits(o, &cfg->area[o->area])) o->mode = HV_MODE_OFF;", ""),
    ("an outlet with no area left running", CLIM, "            o->area = 0;\n            o->mode = HV_MODE_OFF;", "            o->area = 0;"),
    ("a role change drops the hand setting", CLIM, "        hv_outlet_set_role(&t, (uint8_t)v, a->phase);\n        t.mode = mode;", "        hv_outlet_set_role(&t, (uint8_t)v, a->phase);\n        (void)mode;"),
    ("no-power alarm at once", CLIM, " && on_for >= HV_NO_POWER_GRACE_S", ""),
    ("no-power alarm on a plug that doesn't measure", CLIM, "    if (!isnan(watts)) {", "    {"),
    ("on-too-long alarm never raised", CLIM, "    if (rt->on && o->max_on_min && on_for >= (uint32_t)o->max_on_min * 60u) bits |= HV_ALARM_ON_TOO_LONG;", ""),
    ("rewire forgets an outlet's settings", WIRING, "        if (same >= 0) {\n            oc = old[same];", "        if (false) {\n            oc = old[same];"),
    ("two outlets with one name", WIRING, "            if (strcmp(cl->outlet[j].name, name) == 0) {\n                say(note, nl, \"outlet %d: the same name as outlet %d\", i + 1, j + 1);\n                return false;\n            }", ""),
    ("outlet command takes a number for its role", CMD, "    } else {\n        return hv_jr_int(p, t, tok, v);\n    }", "    }\n    if (hv_jr_int(p, t, tok, v)) return true;"),
    ("rule order ignored, the last wins", CLIM, "    for (int k = 0; k < c->cfg.nrules; k++) {   /* the first rule", "    for (int k = c->cfg.nrules - 1; k >= 0; k--) {   /* the first rule"),
    ("a rule's band ignored", CLIM, "case HV_OP_ABOVE: return was ? v > q->value - q->band : v >= q->value;", "case HV_OP_ABOVE: return (void)was, v >= q->value;"),
    ("a rule's hold time ignored", CLIM, "} else if (rr->applies && r->on && s->now_s - rr->since_s < r->hold_s) {", "} else if (false) {"),
    ("a missing reading counts as zero", CLIM, "rr->cond[q] = has && cond_holds(&r->cond[q], rr->cond[q], v);", "rr->cond[q] = (has || true) && cond_holds(&r->cond[q], rr->cond[q], v);"),
    ("a switched-off rule still applies", CLIM, "        bool all = r->on;\n", "        bool all = true;\n"),
    ("a rule may read its own outlet", CLIM, "if (q->of >= cfg->noutlets || q->of == r->outlet) return false;", "if (q->of >= cfg->noutlets) return false;"),
    ("a fast swing turns running outlets off", CLIM, "w[i].on && !c->rt[i].on &&\n            (w[i].why == HV_WHY_TARGET", "w[i].on &&\n            (w[i].why == HV_WHY_TARGET"),
    ("settling never gives up", CLIM, "if (art->settling && s->now_s - art->settle_since_s < c->cfg.area[area].settle_s && w[i].on", "if (art->settling && w[i].on"),
    ("VPD mode ignored", CLIM, "    if (follows_rh && a->vpd_on && art->rh_target_x10 >= 0) set = art->rh_target_x10;", "    (void)follows_rh;"),
    ("VPD humidity aimed past the too-humid limit", CLIM, "ac->max_rh * 10 - 20 < HV_SET_RH_MAX\n                                                                         ? ac->max_rh * 10 - 20 : HV_SET_RH_MAX", "HV_SET_RH_MAX"),
    ("the day VPD used at night", CLIM, "art->day ? ac->vpd_day_x100 : ac->vpd_night_x100", "ac->vpd_day_x100"),
    ("rates read backwards", CLIM, "(double)(air->temp_c10 - art->hist_t[oldest]) / span", "(double)(art->hist_t[oldest] - air->temp_c10) / span"),
    ("a lost air sensor keeps its old rate", CLIM, "    if (!art->air_ok) {\n        art->hist_n = 0;", "    if (false) {\n        art->hist_n = 0;"),
    ("rules keep old outlet numbers after a re-wire", WIRING, "        r.outlet = (uint8_t)(to < 0 ? 0 : to);", "        r.outlet = (uint8_t)(to < 0 ? 0 : r.outlet);"),
    ("a rule for an unwired outlet kept", WIRING, "        if (!gone) cl->rule[kept++] = r;", "        if (!gone || true) cl->rule[kept++] = r;"),
    ("a rule's band dropped from the command", CMD, "    q->band = band;", "    q->band = 0;"),
    ("heater plug without its self-off timer", PLUGS, "p->want && p->watchdog\n", "false\n"),
    ("plug never refreshed", PLUGS, "return now_s - p->last_ok_s >= HV_PLUG_REFRESH_S;", "return false;"),
    ("plug in the wrong state left alone", PLUGS, "if (p->acked && p->output != p->acked_on) p->acked = false;", ""),
    ("one plug for two outlets", WIRING, "if (!index_of(p, t, pt, w->nplugs, &idx) || plug_used[idx]) {", "if (!index_of(p, t, pt, w->nplugs, &idx) || (plug_used[idx] && false)) {"),
    ("an outlet on a pump's channel", WIRING, "if (!index_of(p, t, ot, HV_OUTPUTS_MAX, &idx) || out_used[idx]) {", "if (!index_of(p, t, ot, HV_OUTPUTS_MAX, &idx) || (out_used[idx] && false)) {"),
    ("two areas on one air sensor", WIRING, "            if (w->area_air[j] == air) {", "            if (false) {"),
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
