/* The controller's decisions around the watering logic: commands, the bench
 * wiring, what goes to flash, inputs, outputs, air sensors and the clock.
 * Also writes reply and boot payloads for the contract check. */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "hv_cmd.h"
#include "hv_io.h"
#include "hv_jr.h"
#include "hv_link.h"
#include "hv_json.h"
#include "hv_store.h"
#include "hv_wiring.h"
#include "sim.h"

static const char *g_dir;
static char g_reply[256];

static void save(const char *schema, const char *name, const char *text)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s__%s.json", g_dir, schema, name);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(text, f); fclose(f); }
}

static hv_cmd_result_t cmd(garden_t *g, const char *json)
{
    return hv_cmd_handle(&g->c, NULL, &g->s, json, strlen(json), g_reply, sizeof g_reply);
}

/* ---- JSON reader ---- */

TEST(json_reader_reads_what_it_should_and_nothing_else)
{
    hv_jr_tok_t t[32];
    const char *ok = " {\"a\": [1, -2, {\"b\": \"x y\"}], \"c\": true, \"d\": null, \"e\": 1.5e3} ";
    int n = hv_jr_parse(ok, strlen(ok), t, 32);
    CHECK(n > 0);
    int32_t v;
    CHECK(hv_jr_int(ok, t, hv_jr_item(t, hv_jr_get(ok, t, 0, "a"), 1), &v) && v == -2);
    CHECK(hv_jr_is(ok, t, hv_jr_get(ok, t, hv_jr_item(t, hv_jr_get(ok, t, 0, "a"), 2), "b"), "x y"));
    CHECK(!hv_jr_int(ok, t, hv_jr_get(ok, t, 0, "e"), &v));        /* a fraction isn't a whole number */
    CHECK_EQ(hv_jr_get(ok, t, 0, "zz"), -1);
    CHECK_EQ(hv_jr_item(t, hv_jr_get(ok, t, 0, "a"), 3), -1);
    const char *bad[] = {
        "", "{", "{}}", "{\"a\":1,}", "{\"a\" 1}", "[1 2]", "{\"a\":1,\"a\":2}", "01", "-", "1.", "\"\\q\"",
        "\"tab\there\"", "{\"a\":tru}", "[[[[[[[1]]]]]]]", "{} x", "\"\\u12G4\"", "nul",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        if (hv_jr_parse(bad[i], strlen(bad[i]), t, 32) >= 0) {
            printf("  accepted: %s\n", bad[i]);
            CHECK(0);
        }
    }
    CHECK_EQ(hv_jr_parse("[1,2,3,4]", 9, t, 4), -1);                /* more tokens than room */
    CHECK(hv_jr_int("2147483647", t, 0, &v) || hv_jr_parse("2147483647", 10, t, 4) == 1);
    hv_jr_parse("2147483648", 10, t, 4);
    CHECK(!hv_jr_int("2147483648", t, 0, &v));                     /* past int32 */
    hv_jr_parse("-2147483648", 11, t, 4);
    CHECK(hv_jr_int("-2147483648", t, 0, &v) && v == INT32_MIN);
    char s[4];
    hv_jr_parse("\"abcd\"", 6, t, 4);
    CHECK(!hv_jr_str("\"abcd\"", t, 0, s, sizeof s));               /* doesn't fit: refused, not cut */
    char roomy[16];
    hv_jr_parse("\"a\\\"b\"", 6, t, 4);
    CHECK(!hv_jr_str("\"a\\\"b\"", t, 0, roomy, sizeof roomy));     /* escapes refused, though it fits */
    hv_jr_parse("\"ab\"", 4, t, 4);
    CHECK(hv_jr_str("\"ab\"", t, 0, roomy, sizeof roomy) && strcmp(roomy, "ab") == 0);
}

TEST(json_reader_survives_any_bytes)
{
    /* Random and mutated input: never a crash or an out-of-bounds read
     * (the build runs with the address sanitizer). */
    hv_jr_tok_t t[64];
    char buf[96];
    const char *seed = "{\"v\":1,\"id\":\"x\",\"cmd\":\"set\",\"args\":{\"zone\":1,\"key\":\"dose_s\",\"value\":5}}";
    unsigned r = 12345;
    for (int i = 0; i < 20000; i++) {
        size_t n = strlen(seed);
        memcpy(buf, seed, n);
        for (int k = 0; k < 1 + i % 4; k++) {
            r = r * 1103515245u + 12345u;
            buf[(r >> 8) % n] = (char)(r >> 16);
        }
        r = r * 1103515245u + 12345u;
        size_t len = (r >> 8) % (n + 1);
        char *heap = malloc(len ? len : 1);   /* exact size, so ASan sees any read past the end */
        memcpy(heap, buf, len);
        int got = hv_jr_parse(heap, len, t, 64);
        if (got > 0) {
            int32_t v;
            char s[8];
            for (int k = 0; k < got; k++) { hv_jr_int(heap, t, k, &v); hv_jr_str(heap, t, k, s, sizeof s); }
            hv_jr_get(heap, t, 0, "args");
        }
        free(heap);
    }
    CHECK(1);
}

/* ---- Commands ---- */

static int read_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

/* Every command the contract allows is carried out, and every one it refuses
 * is refused, so Home Assistant and the board can't disagree. */
TEST(commands_agree_with_the_contract)
{
    const char *base = "../../contract/examples";
    char path[600], buf[1024];
    int valid = 0, invalid = 0;
    for (int pass = 0; pass < 2; pass++) {
        snprintf(path, sizeof path, "%s/%s/cmd", base, pass ? "invalid" : "valid");
        DIR *d = opendir(path);
        CHECK(d != NULL);
        if (!d) return;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strstr(e->d_name, ".json")) continue;
            char file[900];
            snprintf(file, sizeof file, "%s/%s", path, e->d_name);
            garden_t g;
            garden_init(&g, 5, 60);
            /* Two grow areas and five outlets, for the area and outlet commands. */
            hv_climate_cfg_t cc = {.nareas = 2, .noutlets = 5};
            cc.area[0] = cc.area[1] = hv_area_new();
            static const int roles[5] = {HV_ROLE_LIGHT, HV_ROLE_LIGHT, HV_ROLE_HEATER, HV_ROLE_EXHAUST, HV_ROLE_FAN};
            for (int o = 0; o < 5; o++) hv_outlet_set_role(&cc.outlet[o], (uint8_t)roles[o], HV_PHASE_VEG);
            /* and two rules, for rule_set and rule_clear to replace and remove */
            cc.nrules = 2;
            cc.rule[0] = cc.rule[1] = (hv_rule_t){.on = true, .outlet = 4, .action = HV_ACT_RULE_ON, .nconds = 1,
                                                  .cond = {{HV_SRC_TEMP, 0, HV_OP_ABOVE, 250, 0}}};
            hv_climate_t clim;
            hv_climate_init(&clim, &cc, 0);
            int n = read_file(file, buf, sizeof buf);
            CHECK(n > 0);
            hv_cmd_result_t r = hv_cmd_handle(&g.c, &clim, &g.s, buf, (size_t)n, g_reply, sizeof g_reply);
            bool refused = !r.reply || r.reason == HV_R_BAD_ARGS || r.reason == HV_R_UNKNOWN_CMD;
            if (refused != (pass == 1)) {
                printf("  %s %s: reply %d reason %s\n", pass ? "accepted" : "refused", e->d_name, r.reply,
                       hv_reason_str(r.reason));
                CHECK(0);
            }
            pass ? invalid++ : valid++;
        }
        closedir(d);
    }
    CHECK(valid >= 8);
    CHECK(invalid >= 10);
}

TEST(commands_do_what_they_say)
{
    garden_t g;
    garden_init(&g, 3, 60);
    hv_cmd_result_t r = cmd(&g, "{\"v\":1,\"id\":\"a1\",\"cmd\":\"set\",\"args\":{\"zone\":2,\"key\":\"dose_s\",\"value\":25}}");
    CHECK(r.reply && r.reason == HV_OK && r.cfg_changed);
    CHECK_EQ(g.c.cfg.zone[1].dose_s, 25);
    CHECK(strstr(g_reply, "\"id\":\"a1\"") && strstr(g_reply, "\"ok\":true"));
    r = cmd(&g, "{\"v\":1,\"id\":\"a2\",\"cmd\":\"set\",\"args\":{\"zone\":2,\"key\":\"dose_s\",\"value\":500}}");
    CHECK(r.reason == HV_R_OVER_LIMIT && !r.cfg_changed);
    CHECK_EQ(g.c.cfg.zone[1].dose_s, 25);                          /* refused: old value kept */
    r = cmd(&g, "{\"v\":1,\"id\":\"a3\",\"cmd\":\"set\",\"args\":{\"zone\":4,\"key\":\"dose_s\",\"value\":5}}");
    CHECK_EQ(r.reason, HV_R_BAD_ARGS);                             /* only 3 zones */
    r = cmd(&g, "{\"v\":1,\"id\":\"a4\",\"cmd\":\"set\",\"args\":{\"zone\":1,\"key\":\"pump\",\"value\":5}}");
    CHECK_EQ(r.reason, HV_R_BAD_ARGS);                             /* wiring isn't a setting */
    CHECK_EQ(g.c.cfg.zone[0].pump_out, 0);
    r = cmd(&g, "{\"v\":1,\"id\":\"a5\",\"cmd\":\"set_name\",\"args\":{\"zone\":1,\"name\":\"Tomato\"}}");
    CHECK(r.reason == HV_OK && strcmp(g.c.cfg.zone[0].name, "Tomato") == 0);
    r = cmd(&g, "{\"v\":1,\"id\":\"a6\",\"cmd\":\"calibrate\",\"args\":{\"sensor\":3,\"cal_dry\":19000,\"cal_wet\":9000}}");
    CHECK(r.reason == HV_OK && g.c.cfg.sensor[2].cal_dry == 19000 && g.c.cfg.sensor[2].cal_wet == 9000);
    r = cmd(&g, "{\"v\":1,\"id\":\"a7\",\"cmd\":\"stop\"}");
    CHECK(r.reason == HV_OK && r.state_changed && g.c.p.stopped);
    r = cmd(&g, "{\"v\":1,\"id\":\"a8\",\"cmd\":\"water_now\",\"args\":{\"zone\":1,\"s\":5}}");
    CHECK_EQ(r.reason, HV_R_STOPPED);
    CHECK(strstr(g_reply, "\"reason\":\"stopped\""));
    r = cmd(&g, "{\"v\":1,\"id\":\"a9\",\"cmd\":\"resume\"}");
    CHECK(!g.c.p.stopped);
    r = cmd(&g, "{\"v\":1,\"id\":\"b1\",\"cmd\":\"water_now\",\"args\":{\"zone\":1,\"s\":5}}");
    CHECK_EQ(r.reason, HV_OK);
    CHECK_EQ(g.c.rt[0].state, HV_Z_DOSING);
    save("reply", "ok", g_reply);
    r = cmd(&g, "{\"v\":1,\"id\":\"b2\",\"cmd\":\"water_now\",\"args\":{\"zone\":1,\"s\":5}}");
    CHECK_EQ(r.reason, HV_R_BUSY);
    save("reply", "busy", g_reply);
    r = cmd(&g, "{\"v\":1,\"id\":\"b3\",\"cmd\":\"dance\",\"args\":{}}");
    CHECK_EQ(r.reason, HV_R_UNKNOWN_CMD);
    save("reply", "unknown_cmd", g_reply);
    r = cmd(&g, "{\"v\":1,\"id\":\"b4\",\"cmd\":\"stop\",\"args\":{}}");
    CHECK_EQ(r.reason, HV_R_BAD_ARGS);
    CHECK(!g.c.p.stopped);                                         /* refused means not done */
    save("reply", "bad_args", g_reply);
    r = cmd(&g, "{\"v\":1,\"id\":\"has space\",\"cmd\":\"stop\"}");
    CHECK(!r.reply && !g.c.p.stopped);                             /* no id to answer: nothing done */
    r = cmd(&g, "{\"v\":1,\"id\":\"b5\",\"cmd\":\"stop\",\"cmd\":\"resume\"}");
    CHECK(!r.reply && !g.c.p.stopped);                             /* two cmd keys: which one? neither */
    r = cmd(&g, "{\"v\":2,\"id\":\"b6\",\"cmd\":\"stop\"}");
    CHECK(r.reason == HV_R_BAD_ARGS && !g.c.p.stopped);
    r = cmd(&g, "{\"v\":1,\"id\":\"b7\",\"cmd\":\"set\",\"args\":{\"zone\":1,\"key\":\"dose_s\",\"value\":10,\"pump\":2}}");
    CHECK(r.reason == HV_R_BAD_ARGS);                              /* an extra argument */
}

TEST(clear_lock_one_or_all)
{
    garden_t g;
    garden_init(&g, 2, 60);
    g.c.p.lock[0] = HV_LOCK_NO_RISE;
    g.c.p.lock[1] = HV_LOCK_NO_RISE;
    g.c.rt[0].state = g.c.rt[1].state = HV_Z_LOCKED;
    hv_cmd_result_t r = cmd(&g, "{\"v\":1,\"id\":\"c1\",\"cmd\":\"clear_lock\",\"args\":{\"zone\":2}}");
    CHECK(r.reason == HV_OK && r.state_changed);
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NO_RISE);
    CHECK_EQ(g.c.p.lock[1], HV_LOCK_NONE);
    r = cmd(&g, "{\"v\":1,\"id\":\"c2\",\"cmd\":\"clear_lock\",\"args\":{\"zone\":\"every\"}}");
    CHECK_EQ(r.reason, HV_R_BAD_ARGS);
    r = cmd(&g, "{\"v\":1,\"id\":\"c3\",\"cmd\":\"clear_lock\",\"args\":{\"zone\":\"all\"}}");
    CHECK_EQ(g.c.p.lock[0], HV_LOCK_NONE);
}

TEST(boot_event)
{
    char b[128];
    int n = hv_boot_json("brownout", "0.2.0", b, sizeof b);
    CHECK(n > 0);
    save("harvest.event", "boot", b);
    CHECK_EQ(hv_boot_json("gremlins", "0.2.0", b, sizeof b), -1);
    CHECK_EQ(hv_boot_json("panic", "0.2.0", b, 20), -1);
}

/* ---- Wiring ---- */

#define WIRING \
    "{\"v\":1,\"board\":\"home-1\",\"max_pumps_at_once\":1,\"reservoirs\":[\"RODI\",\"Tap\"]," \
    "\"sensors\":[{\"type\":\"capacitive\",\"valid\":[200,26000],\"temp_coeff\":-40,\"temp_ref_c10\":200}," \
    "{\"type\":\"capacitive\",\"valid\":[200,26000]},{\"type\":\"capacitive\",\"valid\":[200,26000]}]," \
    "\"zones\":[{\"name\":\"Pot 1\",\"reservoir\":1,\"pump\":1,\"valve\":2,\"sensors\":[1,2]}," \
    "{\"name\":\"Pot 2\",\"reservoir\":1,\"pump\":1,\"valve\":3,\"sensors\":[3]}]," \
    "\"nodes\":[{\"name\":\"Bench\",\"mac\":\"40:4c:ca:01:02:03\",\"key\":\"0123456789abcdef\",\"probes\":[1,2,3,null]}]}"

static bool apply(hv_wiring_t *w, const char *json, char *note)
{
    return hv_wiring_apply(w, json, strlen(json), note, 160);
}

TEST(wiring_is_read_and_new_zones_start_off)
{
    hv_wiring_t w;
    memset(&w, 0, sizeof w);
    char note[160];
    CHECK(apply(&w, WIRING, note));
    CHECK(strcmp(w.board, "home-1") == 0);
    CHECK_EQ(w.cfg.nzones, 2);
    CHECK_EQ(w.cfg.zone[1].pump_out, 0);
    CHECK_EQ(w.cfg.zone[1].valve_out, 2);
    CHECK_EQ(w.cfg.zone[0].sensor[1], 1);
    CHECK(!w.cfg.zone[0].enabled && !w.cfg.zone[1].enabled);
    CHECK_EQ(w.cfg.sensor[0].temp_coeff, -40);
    CHECK_EQ(w.cfg.sensor[0].cal_dry, 0);                          /* uncalibrated: reads as a fault */
    hv_reading_t r = {.ok = true, .raw = 15000, .temp_c10 = HV_TEMP_UNKNOWN};
    CHECK_EQ(hv_sensor_pct(&w.cfg.sensor[0], r), -1);
    CHECK_EQ(w.nnodes, 1);
    CHECK_EQ(w.node[0].mac[5], 3);
    CHECK_EQ(w.node[0].sensor[3], HV_NODE_NO_SENSOR);
    CHECK(strcmp(w.node_key[0], "0123456789abcdef") == 0);
}

TEST(rewiring_keeps_settings_and_calibration)
{
    hv_wiring_t w;
    memset(&w, 0, sizeof w);
    char note[160];
    CHECK(apply(&w, WIRING, note));
    w.cfg.zone[0].enabled = true;
    w.cfg.zone[0].dose_s = 42;
    w.cfg.sensor[1].cal_dry = 19000;
    w.cfg.sensor[1].cal_wet = 9000;
    /* The board's own printout (no keys) applied back changes nothing. */
    char dump[2048];
    int n = hv_wiring_json(&w, dump, sizeof dump);
    CHECK(n > 0 && !strstr(dump, "0123456789abcdef"));
    hv_wiring_t before = w;
    CHECK(apply(&w, dump, note));
    CHECK(memcmp(&before, &w, sizeof w) == 0);
    /* Sensor 2 changes type: its old calibration no longer means anything. */
    char swapped[2048];
    const char *second = strstr(strstr(dump, "capacitive") + 1, "capacitive");
    snprintf(swapped, sizeof swapped, "%.*sload_cell%s", (int)(second - dump), dump, second + strlen("capacitive"));
    CHECK(apply(&w, swapped, note));
    CHECK_EQ(w.cfg.sensor[1].cal_dry, 0);
    CHECK_EQ(w.cfg.zone[0].dose_s, 42);
    CHECK(w.cfg.zone[0].enabled);
}

TEST(wiring_that_cannot_work_is_refused_whole)
{
    char note[160];
    const char *bad[][2] = {
        {"\"valve\":3,\"sensors\":[3]", "\"sensors\":[3]"},             /* shared pump, zone 2 has no valve */
        {"\"valve\":3", "\"valve\":2"},                                 /* two zones on one valve */
        {"\"probes\":[1,2,3,null]", "\"probes\":[1,1,3,null]"},         /* one sensor fed twice */
        {"\"probes\":[1,2,3,null]", "\"probes\":[1,2,4]"},              /* no sensor 4 */
        {"\"sensors\":[3]", "\"sensors\":[]"},                          /* a zone with no sensor */
        {"\"reservoir\":1,\"pump\":1,\"valve\":3", "\"reservoir\":3,\"pump\":1,\"valve\":3"},
        {"\"mac\":\"40:4c:ca:01:02:03\",\"key\":\"0123456789abcdef\",", "\"mac\":\"40:4c:ca:09:09:09\","}, /* new node, no key */
        {"\"key\":\"0123456789abcdef\"", "\"key\":\"short\""},
        {"\"board\":\"home-1\"", "\"board\":\"home/1\""},              /* would break the MQTT topic */
        {"\"name\":\"Pot 1\"", "\"name\":\"Pot \\\"1\\\"\""},
        {"\"max_pumps_at_once\":1", "\"max_pumps_at_once\":9"},
        {"\"valid\":[200,26000]}", "\"valid\":[26000,200]}"},
        {"\"v\":1", "\"v\":1,\"pump_power\":1"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char doc[2048];
        const char *at = strstr(WIRING, bad[i][0]);
        CHECK(at != NULL);
        if (!at) continue;
        snprintf(doc, sizeof doc, "%.*s%s%s", (int)(at - WIRING), WIRING, bad[i][1], at + strlen(bad[i][0]));
        hv_wiring_t w;
        memset(&w, 0, sizeof w);
        CHECK(apply(&w, WIRING, note));
        hv_wiring_t before = w;
        if (apply(&w, doc, note)) {
            printf("  accepted case %zu\n", i);
            CHECK(0);
        }
        CHECK(note[0] != 0);
        CHECK(memcmp(&before, &w, sizeof w) == 0);                 /* refused means untouched */
    }
}

/* ---- Flash ---- */

TEST(flash_blobs_are_checked)
{
    hv_persist_t p = {.day = 20000, .stopped = true}, back;
    p.lock[3] = HV_LOCK_LEAK;
    uint8_t blob[sizeof p + HV_STORE_OVERHEAD];
    size_t n = hv_store_pack(HV_STORE_PERSIST, &p, sizeof p, blob, sizeof blob);
    CHECK_EQ(n, sizeof blob);
    CHECK(hv_store_unpack(HV_STORE_PERSIST, blob, n, &back, sizeof back));
    CHECK(memcmp(&p, &back, sizeof p) == 0);
    CHECK(!hv_store_unpack(HV_STORE_WIRING, blob, n, &back, sizeof back));   /* wrong kind */
    CHECK(!hv_store_unpack(HV_STORE_PERSIST, blob, n - 1, &back, sizeof back));
    CHECK(!hv_store_unpack(HV_STORE_PERSIST, blob, n, &back, sizeof back - 1));   /* layout changed */
    for (size_t i = 0; i < n; i++) {                                   /* any flipped bit */
        blob[i] ^= 0x10;
        CHECK(!hv_store_unpack(HV_STORE_PERSIST, blob, n, &back, sizeof back));
        blob[i] ^= 0x10;
    }
    blob[6]++;                                                        /* another layout version, CRC made good */
    uint32_t crc = hv_crc32(blob, n - 4);
    for (int i = 0; i < 4; i++) blob[n - 4 + i] = (uint8_t)(crc >> (8 * i));
    CHECK(!hv_store_unpack(HV_STORE_PERSIST, blob, n, &back, sizeof back));
    blob[6]--;
    crc = hv_crc32(blob, n - 4);
    for (int i = 0; i < 4; i++) blob[n - 4 + i] = (uint8_t)(crc >> (8 * i));
    CHECK(hv_store_unpack(HV_STORE_PERSIST, blob, n, &back, sizeof back));   /* and back: accepted */
    CHECK_EQ(hv_store_pack(HV_STORE_PERSIST, &p, sizeof p, blob, sizeof blob - 1), 0);
    CHECK_EQ(hv_crc32((const uint8_t *)"123456789", 9), 0xcbf43926u);   /* the standard check value */
}

/* ---- Inputs and outputs ---- */

TEST(inputs_are_unknown_until_settled_and_ignore_bounce)
{
    hv_deb_t d = {0};
    CHECK_EQ(hv_deb_tri(&d), HV_UNKNOWN);
    hv_deb_feed(&d, true);
    hv_deb_feed(&d, true);
    CHECK_EQ(hv_deb_tri(&d), HV_UNKNOWN);
    hv_deb_feed(&d, true);
    CHECK_EQ(hv_deb_tri(&d), HV_YES);
    bool bounce[] = {false, true, false, true, true, false};
    for (size_t i = 0; i < sizeof bounce; i++) {
        hv_deb_feed(&d, bounce[i]);
        CHECK_EQ(hv_deb_tri(&d), HV_YES);
    }
    for (int i = 0; i < HV_DEBOUNCE; i++) hv_deb_feed(&d, false);
    CHECK_EQ(hv_deb_tri(&d), HV_NO);
}

TEST(each_channel_lands_on_its_own_pin)
{
    bool out[HV_OUTPUTS_MAX] = {false};
    uint8_t b[4];
    for (int n = 0; n < HV_OUTPUTS_MAX; n++) {
        memset(out, 0, sizeof out);
        out[n] = true;
        hv_out_bytes(out, b);
        int set = 0, where = -1;
        for (int i = 0; i < 4; i++) for (int k = 0; k < 8; k++) if (b[i] >> k & 1) { set++; where = i * 8 + k; }
        CHECK_EQ(set, 1);
        CHECK_EQ(where, n);   /* A0 bit 0 is channel 1 ... B1 bit 7 is channel 32 */
    }
}

TEST(outputs_that_cant_be_driven_reset_the_expanders)
{
    hv_outbus_t b = {0};
    CHECK_EQ(hv_outbus_after(&b, true, true, true), HV_OUTBUS_OK);
    CHECK_EQ(hv_outbus_after(&b, false, false, true), HV_OUTBUS_RETRY);
    CHECK_EQ(hv_outbus_after(&b, true, false, true), HV_OUTBUS_RESET);   /* pump meant to be on: 2 strikes */
    CHECK(b.in_reset);
    hv_outbus_release(&b);
    CHECK(!b.in_reset);
    for (int i = 0; i < 4; i++) CHECK_EQ(hv_outbus_after(&b, false, false, false), HV_OUTBUS_RETRY);
    CHECK_EQ(hv_outbus_after(&b, false, false, false), HV_OUTBUS_RESET); /* all off: 5 */
    hv_outbus_release(&b);
    hv_outbus_after(&b, false, false, true);
    CHECK_EQ(hv_outbus_after(&b, true, true, true), HV_OUTBUS_OK);      /* a good write clears the count */
    CHECK_EQ(hv_outbus_after(&b, false, true, true), HV_OUTBUS_RETRY);
}

TEST(an_output_fault_stops_everything_until_resumed)
{
    garden_t g;
    garden_init(&g, 1, 10);
    run_for(&g, 2, 0);
    CHECK_EQ(pumps_on(&g), 1);
    hv_fault_stop(&g.c, &g.s);
    CHECK_EQ(pumps_on(&g), 0);
    char e[128];
    int found = 0;
    for (int i = 0; i < g.c.nevents; i++) {
        if (g.c.events[i].type == HV_EV_STOP && hv_event_json(&g.c.events[i], e, sizeof e) > 0) {
            CHECK(strstr(e, "\"by\":\"output_fault\""));
            save("harvest.event", "stop_output_fault", e);
            found++;
        }
    }
    CHECK_EQ(found, 1);
    run_for(&g, 600, 0);
    CHECK_EQ(pumps_on(&g), 0);
}

/* ---- Air and clock ---- */

TEST(sensirion_words_are_checked_and_converted)
{
    uint8_t w[] = {0xbe, 0xef, 0x92};                                   /* the datasheet's CRC example */
    CHECK_EQ(hv_sensirion_crc(w, 2), 0x92);
    uint16_t v[2];
    CHECK(hv_sensirion_words(w, 1, v) && v[0] == 0xbeef);
    uint8_t two[] = {0x66, 0x66, 0, 0x80, 0x00, 0};
    two[2] = hv_sensirion_crc(two, 2);
    two[5] = hv_sensirion_crc(two + 3, 2);
    CHECK(hv_sensirion_words(two, 2, v));
    two[4] ^= 1;
    CHECK(!hv_sensirion_words(two, 2, v));                              /* a bit flipped on the wire */
    CHECK(fabsf(hv_sht4x_temp_c(0x6666) - 25.0f) < 0.05f);
    CHECK(fabsf(hv_sht4x_rh_pct(0x8000) - 56.5f) < 0.05f);
    CHECK(hv_sht4x_rh_pct(0) == 0.0f && hv_sht4x_rh_pct(0xffff) == 100.0f);
    CHECK(fabsf(hv_scd4x_rh_pct(0x8000) - 50.0f) < 0.05f);
}

TEST(clock_day_and_hour)
{
    int32_t day;
    int8_t hour;
    hv_clock(1000, -18000, 777, &day, &hour);                           /* not set yet */
    CHECK(day == 777 && hour == -1);
    int64_t t = 1798156800;                                             /* 2026-12-25 00:00 UTC */
    hv_clock(t, -18000, 0, &day, &hour);                                /* Toronto: 19:00 on the 24th */
    CHECK_EQ(hour, 19);
    CHECK_EQ(day, 20811);
    hv_clock(t + 5 * 3600, -18000, 0, &day, &hour);                     /* local midnight: next day */
    CHECK(hour == 0 && day == 20812);
    hv_clock(t, 3600 * 5 + 1800, 0, &day, &hour);                       /* India: 05:30 on the 25th */
    CHECK(hour == 5 && day == 20812);
    CHECK_EQ(hv_days_from_civil(1970, 1, 1), 0);
    CHECK_EQ(hv_days_from_civil(2026, 12, 25), 20812);
    CHECK_EQ(hv_days_from_civil(2024, 3, 1) - hv_days_from_civil(2024, 2, 28), 2);   /* leap day */
    CHECK_EQ(hv_days_from_civil(2100, 3, 1) - hv_days_from_civil(2100, 2, 28), 1);   /* not a leap year */
}

/* The bench wiring Ark's Home Assistant package is made from must be one the
 * board takes, and the board's real status for it is what Home Assistant's
 * templates are tested against (ark/tests). */
TEST(arks_wiring_is_accepted_and_its_status_written)
{
    char doc[4096], with_key[4200];
    int n = read_file("../../ark/homeassistant/wiring/home-1.json", doc, sizeof doc);
    CHECK(n > 0);
    if (n <= 0) return;
    char *probes = strstr(doc, "\"probes\"");
    CHECK(probes != NULL);
    if (!probes) return;
    snprintf(with_key, sizeof with_key, "%.*s\"key\":\"0123456789abcdef\",%s", (int)(probes - doc), doc, probes);
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    char note[160];
    if (!hv_wiring_apply(&w, with_key, strlen(with_key), note, sizeof note)) {
        printf("  refused: %s\n", note);
        CHECK(0);
        return;
    }
    static hv_ctrl_t c;
    hv_init(&c, &w.cfg, NULL, 1);
    for (int k = 0; k < w.cfg.nsensors; k++) {
        c.cfg.sensor[k].cal_dry = 20000;
        c.cfg.sensor[k].cal_wet = 8000;
    }
    for (int i = 0; i < w.cfg.nzones; i++) c.cfg.zone[i].enabled = true;
    static hv_nodes_t nodes;
    hv_wiring_nodes(&w, &nodes);
    hv_nodes_init(&nodes);
    static hv_snapshot_t s;
    memset(&s, 0, sizeof s);
    s.now_s = 5000;
    s.day = 1;
    s.hour = 12;
    s.leak_fitted = true;
    const hv_air_t air = {24.5f, 58.2f, 812.0f}, no_air = {NAN, NAN, NAN};
    char buf[16384];

    /* Nothing heard yet: every probe and zone reading is null. */
    hv_nodes_fill(&nodes, s.now_s, &s);
    s.res_low[0] = HV_UNKNOWN;
    hv_step(&c, &s);
    int len = hv_status_json(&c, &s, &nodes, &no_air, w.board, 10, "0.2.0", buf, sizeof buf);
    CHECK(len > 0);
    save("harvest.status", "ark_home_1_nothing_heard", buf);

    /* The node reports; one pot dry and dosing, one probe flagged. */
    hv_link_report_t r = {.seq = 300, .battery_mv = 3420, .temp_c10 = 210, .flags = HV_LINK_F_BATT_LOW,
                          .nprobes = 8, .ok_mask = 0x7f};
    int pct[8] = {10, 12, 55, 60, 40, 44, 70, 0};
    for (int k = 0; k < 8; k++) r.raw[k] = (uint16_t)raw_for_pct(pct[k]);
    uint8_t pkt[HV_LINK_MAX_LEN];
    int pl = hv_link_encode(&r, pkt, sizeof pkt);
    CHECK_EQ(hv_nodes_rx(&nodes, w.node[0].mac, pkt, (size_t)pl, s.now_s - 40), HV_NODE_RX_TAKEN);
    s.res_low[0] = HV_NO;
    s.now_s += 1;
    hv_nodes_fill(&nodes, s.now_s, &s);
    hv_step(&c, &s);
    CHECK_EQ(c.rt[0].state, HV_Z_DOSING);
    len = hv_status_json(&c, &s, &nodes, &air, w.board, 11, "0.2.0", buf, sizeof buf);
    CHECK(len > 0);
    save("harvest.status", "ark_home_1_dosing", buf);

    /* A lock and a leak. */
    c.p.lock[2] = HV_LOCK_NO_RISE;
    c.rt[2].state = HV_Z_LOCKED;
    s.leak = HV_YES;
    s.now_s += 1;
    hv_step(&c, &s);
    len = hv_status_json(&c, &s, &nodes, &air, w.board, 12, "0.2.0", buf, sizeof buf);
    CHECK(len > 0);
    save("harvest.status", "ark_home_1_leak", buf);
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    RUN(json_reader_reads_what_it_should_and_nothing_else);
    RUN(json_reader_survives_any_bytes);
    RUN(commands_agree_with_the_contract);
    RUN(commands_do_what_they_say);
    RUN(clear_lock_one_or_all);
    RUN(boot_event);
    RUN(wiring_is_read_and_new_zones_start_off);
    RUN(rewiring_keeps_settings_and_calibration);
    RUN(wiring_that_cannot_work_is_refused_whole);
    RUN(flash_blobs_are_checked);
    RUN(inputs_are_unknown_until_settled_and_ignore_bounce);
    RUN(each_channel_lands_on_its_own_pin);
    RUN(outputs_that_cant_be_driven_reset_the_expanders);
    RUN(an_output_fault_stops_everything_until_resumed);
    RUN(sensirion_words_are_checked_and_converted);
    RUN(clock_day_and_hour);
    RUN(arks_wiring_is_accepted_and_its_status_written);
    return DONE();
}
