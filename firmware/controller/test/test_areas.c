/* Grow areas, outlets and smart plugs around the climate logic: the bench
 * wiring that says which plug or channel each outlet is and which area it's
 * in, the commands Home Assistant sets an outlet up with, the plug
 * bookkeeping (resend, self-off timer, a plug that came back in the wrong
 * state), and the climate report, written to a folder for the contract
 * check. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "hv_climjson.h"
#include "hv_cmd.h"
#include "hv_wiring.h"
#include "sim.h"

static const char *g_dir;
static char g_reply[256];
static char g_note[160];

static void save(const char *schema, const char *name, const char *text)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s__%s.json", g_dir, schema, name);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(text, f); fclose(f); }
}

/* Two tents. Veg: light, heater, humidifier and exhaust on plugs, a 12 V fan
 * on the board's channel 9. Flower, on its own sensor: light, AC and a
 * dehumidifier on plugs (the dehumidifier on a two-outlet plug's second
 * switch), and a pump on channel 10 left as other. */
static const char *WIRING =
    "{\"v\":1,\"board\":\"home-1\",\"max_pumps_at_once\":1,\"reservoirs\":[\"Water\"],"
    "\"sensors\":[{\"type\":\"capacitive\",\"valid\":[200,26000]},{\"type\":\"capacitive\",\"valid\":[200,26000]}],"
    "\"zones\":[{\"name\":\"Plant 1\",\"reservoir\":1,\"pump\":1,\"valve\":2,\"sensors\":[1],\"area\":1},"
    "{\"name\":\"Plant 2\",\"reservoir\":1,\"pump\":1,\"valve\":3,\"sensors\":[2],\"area\":2}],"
    "\"nodes\":[],"
    "\"plugs\":[{\"name\":\"Veg light\",\"mac\":\"a0:b1:c2:d3:e4:01\"},{\"name\":\"Veg heater\",\"mac\":\"a0:b1:c2:d3:e4:02\"},"
    "{\"name\":\"Veg humidifier\",\"mac\":\"a0:b1:c2:d3:e4:03\"},{\"name\":\"Veg exhaust\",\"mac\":\"a0:b1:c2:d3:e4:04\"},"
    "{\"name\":\"Flower light\",\"mac\":\"a0:b1:c2:d3:e4:05\"},{\"name\":\"Flower AC\",\"mac\":\"a0:b1:c2:d3:e4:06\"},"
    "{\"name\":\"Flower dehu\",\"mac\":\"a0:b1:c2:d3:e4:07\",\"switch\":1}],"
    "\"areas\":[{\"name\":\"Veg\",\"air\":1},{\"name\":\"Flower\",\"air\":2}],"
    "\"outlets\":[{\"name\":\"Veg light\",\"area\":1,\"plug\":1,\"role\":\"light\"},"
    "{\"name\":\"Veg heater\",\"area\":1,\"plug\":2,\"role\":\"heater\"},"
    "{\"name\":\"Veg humidifier\",\"area\":1,\"plug\":3,\"role\":\"humidifier\"},"
    "{\"name\":\"Veg exhaust\",\"area\":1,\"plug\":4,\"role\":\"exhaust\"},"
    "{\"name\":\"Veg fan\",\"area\":1,\"out\":9,\"role\":\"fan\"},"
    "{\"name\":\"Flower light\",\"area\":2,\"plug\":5,\"role\":\"light\"},"
    "{\"name\":\"Flower AC\",\"area\":2,\"plug\":6,\"role\":\"ac\"},"
    "{\"name\":\"Flower dehu\",\"area\":2,\"plug\":7,\"role\":\"dehumidifier\"},"
    "{\"name\":\"Flower pump\",\"area\":2,\"out\":10}]}";

enum { VEG_LIGHT, VEG_HEATER, VEG_HUMID, VEG_EXHAUST, VEG_FAN, FLO_LIGHT, FLO_AC, FLO_DEHU, FLO_PUMP };

static bool apply(hv_wiring_t *w, const char *json) { return hv_wiring_apply(w, json, strlen(json), g_note, sizeof g_note); }

/* WIRING with one piece of text swapped, to break or change it. */
static bool apply_swapped(hv_wiring_t *w, const char *from, const char *to)
{
    static char buf[6144];
    const char *at = strstr(WIRING, from);
    CHECK(at != NULL);
    if (!at) return true;
    snprintf(buf, sizeof buf, "%.*s%s%s", (int)(at - WIRING), WIRING, to, at + strlen(from));
    return apply(w, buf);
}

TEST(wiring_names_areas_outlets_and_what_switches_each)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    if (g_note[0]) printf("  note: %s\n", g_note);
    CHECK_EQ(w.clim.nareas, 2);
    CHECK_EQ(w.clim.noutlets, 9);
    CHECK_EQ(w.nplugs, 7);
    CHECK_EQ(w.area_air[1], 2);
    CHECK_EQ(w.outlet_act[VEG_FAN].kind, HV_ACT_OUT);
    CHECK_EQ(w.outlet_act[VEG_FAN].idx, 8);
    CHECK_EQ(w.outlet_act[FLO_DEHU].kind, HV_ACT_PLUG);
    CHECK_EQ(w.outlet_act[FLO_DEHU].idx, 6);
    CHECK_EQ(w.outlet_act[FLO_PUMP + 1].kind, HV_ACT_NONE);
    CHECK_EQ(w.plug[6].sw, 1);
    CHECK_EQ(w.clim.outlet[FLO_DEHU].area, 1);
    CHECK_EQ(w.clim.outlet[FLO_DEHU].role, HV_ROLE_DEHUMIDIFIER);
    CHECK_EQ(w.clim.outlet[FLO_DEHU].reading, HV_READ_RH);
    CHECK_EQ(w.clim.outlet[FLO_PUMP].role, HV_ROLE_OTHER);          /* no role given */
    CHECK_EQ(w.clim.outlet[VEG_HEATER].day_set, 250);               /* veg starting values */
    CHECK_EQ(w.clim.outlet[VEG_HEATER].mode, HV_MODE_AUTO);
    CHECK(!w.clim.area[0].enabled);   /* a new area starts off, so nothing runs yet */
    CHECK_EQ(w.zone_area[1], 1);

    /* What the board prints reads back to the same wiring. */
    static char out[6144];
    CHECK(hv_wiring_json(&w, out, sizeof out) > 0);
    static hv_wiring_t again;
    memset(&again, 0, sizeof again);
    CHECK(apply(&again, out));
    CHECK(memcmp(again.outlet_act, w.outlet_act, sizeof w.outlet_act) == 0);
    CHECK(memcmp(again.clim.outlet, w.clim.outlet, sizeof w.clim.outlet) == 0);
    CHECK(memcmp(again.plug, w.plug, sizeof w.plug) == 0);
    CHECK(memcmp(again.zone_area, w.zone_area, sizeof w.zone_area) == 0);
    CHECK(strstr(out, "{\"name\":\"Veg fan\",\"area\":1,\"out\":9,\"role\":\"fan\"}") != NULL);
}

TEST(wiring_that_could_switch_the_wrong_thing_is_refused_whole)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    static hv_wiring_t before;
    before = w;
    struct { const char *from, *to, *why; } bad[] = {
        {"\"plug\":4,", "\"plug\":1,", "one plug for two outlets"},
        {"\"out\":9", "\"out\":1", "an outlet on a pump's channel"},
        {"\"out\":9", "\"out\":3", "an outlet on a valve's channel"},
        {"\"out\":9", "\"out\":10", "two outlets on one channel"},
        {"\"out\":9", "\"plug\":8", "a plug that isn't listed"},
        {"\"out\":9", "\"out\":9,\"plug\":3", "two ways at once"},
        {"\"area\":1,\"out\":9,", "\"area\":1,", "no way to switch it"},
        {"\"role\":\"fan\"", "\"role\":\"fans\"", "a role it doesn't know"},
        {"\"role\":\"fan\"", "\"role\":5", "a role that isn't a name"},
        {"\"name\":\"Flower pump\",\"area\":2", "\"name\":\"Flower pump\",\"area\":3", "an outlet in no area"},
        {"\"name\":\"Flower pump\"", "\"name\":\"Flower AC\"", "two outlets with one name"},
        {"\"name\":\"Flower pump\",\"area\":2,", "\"name\":\"Flower pump\",\"area\":2,\"watts\":5,", "a key it doesn't know"},
        {"\"air\":2", "\"air\":1", "two areas on one air sensor"},
        {"\"air\":2", "\"air\":3", "an air sensor that doesn't exist"},
        {"\"air\":2}", "\"air\":2,\"devices\":{}}", "the old area form"},
        {"\"sensors\":[2],\"area\":2", "\"sensors\":[2],\"area\":3", "a zone in an area that doesn't exist"},
        {"\"switch\":1", "\"switch\":4", "a switch past what a plug has"},
        {"e4:05\"}", "e4:01\"}", "the same plug twice"},
        {"\"name\":\"Veg\"", "\"name\":\"V\\\"g\"", "a name that would break the JSON"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        if (apply_swapped(&w, bad[i].from, bad[i].to)) {
            printf("  accepted: %s\n", bad[i].why);
            CHECK(0);
        }
        CHECK(memcmp(&w, &before, sizeof w) == 0);   /* nothing half-applied */
    }
}

TEST(a_rewire_keeps_each_outlets_settings_by_name)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    hv_area_preset(&w.clim, 1, HV_PHASE_FLOWER);
    w.clim.area[1].enabled = true;
    w.clim.area[1].max_rh = 60;
    w.clim.outlet[FLO_DEHU].day_set = 520;          /* tuned from Home Assistant */
    w.clim.outlet[FLO_DEHU].watts_min = 300;
    w.clim.outlet[FLO_PUMP].role = HV_ROLE_FAN;      /* the pump set up as a fan there */
    /* Two rules from Home Assistant: the AC holds the pump off, and the pump
     * runs while the dehumidifier draws power. */
    hv_rule_t r0 = {.on = true, .outlet = FLO_PUMP, .action = HV_ACT_RULE_OFF, .nconds = 1,
                    .cond = {{HV_SRC_OUTLET_ON, FLO_AC, HV_OP_IS, 1, 0}}};
    hv_rule_t r1 = {.on = true, .outlet = FLO_PUMP, .action = HV_ACT_RULE_ON, .nconds = 2,
                    .cond = {{HV_SRC_WATTS, FLO_DEHU, HV_OP_ABOVE, 50, 5}, {HV_SRC_TEMP, 1, HV_OP_ABOVE, 200, 0}}};
    hv_rule_t r2 = {.on = true, .outlet = VEG_FAN, .action = HV_ACT_RULE_ON, .nconds = 1,
                    .cond = {{HV_SRC_OUTLET_ON, VEG_EXHAUST, HV_OP_IS, 1, 0}}};
    w.clim.rule[0] = r0;
    w.clim.rule[1] = r1;
    w.clim.rule[2] = r2;
    w.clim.nrules = 3;
    /* A new outlet goes in first, so every other one moves down a place. */
    CHECK(apply_swapped(&w, "\"outlets\":[", "\"outlets\":[{\"name\":\"Flower heater\",\"area\":2,\"out\":11,\"role\":\"heater\"},"));
    if (g_note[0]) printf("  note: %s\n", g_note);
    CHECK_EQ(w.clim.noutlets, 10);
    CHECK(w.clim.area[1].enabled);
    CHECK_EQ(w.clim.area[1].max_rh, 60);
    CHECK_EQ(w.clim.outlet[FLO_DEHU + 1].day_set, 520);
    CHECK_EQ(w.clim.outlet[FLO_DEHU + 1].watts_min, 300);
    CHECK_EQ(w.outlet_act[FLO_DEHU + 1].idx, 6);
    CHECK_EQ(w.clim.outlet[FLO_PUMP + 1].role, HV_ROLE_FAN);   /* Home Assistant's role, not the wiring's */
    CHECK_EQ(w.clim.outlet[0].role, HV_ROLE_HEATER);
    CHECK_EQ(w.clim.outlet[0].day_set, 240);         /* new, so flower's starting values */
    CHECK_EQ(w.clim.nrules, 3);                      /* the rules follow their outlets down a place */
    CHECK_EQ(w.clim.rule[0].outlet, FLO_PUMP + 1);
    CHECK_EQ(w.clim.rule[0].cond[0].of, FLO_AC + 1);
    CHECK_EQ(w.clim.rule[1].cond[0].of, FLO_DEHU + 1);
    CHECK_EQ(w.clim.rule[1].cond[1].of, 1);          /* an area, not an outlet: unchanged */
    CHECK(w.clim.rule[0].on && w.clim.rule[1].on);
    /* The veg exhaust unplugged: the rule reading it goes, the others stay. */
    CHECK(apply_swapped(&w, "{\"name\":\"Veg exhaust\",\"area\":1,\"plug\":4,\"role\":\"exhaust\"},", ""));
    CHECK_EQ(w.clim.nrules, 2);
    CHECK_EQ(w.clim.rule[0].outlet, FLO_PUMP - 1);
    CHECK_EQ(w.clim.rule[1].cond[0].of, FLO_DEHU - 1);
    CHECK(apply_swapped(&w, "\"outlets\":[", "\"outlets\":[{\"name\":\"Flower heater\",\"area\":2,\"out\":11,\"role\":\"heater\"},"));
    /* An outlet moved to an area whose limits it breaks is turned off. */
    w.clim.outlet[VEG_HEATER + 1].day_set = 295;     /* fine for veg (too hot at 30.0) */
    CHECK(apply_swapped(&w, "\"name\":\"Veg heater\",\"area\":1", "\"name\":\"Veg heater\",\"area\":2"));
    CHECK_EQ(w.clim.outlet[VEG_HEATER].area, 1);
    CHECK_EQ(w.clim.outlet[VEG_HEATER].mode, HV_MODE_OFF);   /* flower is too hot at 29.0 */
    /* The wiring from before areas existed: no areas, no plugs, no outlets. */
    const char *old = "{\"v\":1,\"board\":\"home-1\",\"max_pumps_at_once\":1,\"reservoirs\":[\"Water\"],"
                      "\"sensors\":[{\"type\":\"capacitive\",\"valid\":[200,26000]}],"
                      "\"zones\":[{\"name\":\"Plant 1\",\"reservoir\":1,\"pump\":1,\"sensors\":[1]}],\"nodes\":[]}";
    CHECK(apply(&w, old));
    CHECK_EQ(w.clim.nareas, 0);
    CHECK_EQ(w.clim.noutlets, 0);
    CHECK_EQ(w.nplugs, 0);
    CHECK_EQ(w.zone_area[0], -1);
}

static hv_reason_t cmd(garden_t *g, hv_climate_t *cl, const char *json)
{
    hv_cmd_result_t r = hv_cmd_handle(&g->c, cl, &g->s, json, strlen(json), g_reply, sizeof g_reply);
    CHECK(r.reply);
    CHECK_EQ(r.clim_changed, r.reason == HV_OK);
    return r.reason;
}

TEST(home_assistant_sets_up_each_outlet_and_area)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    static hv_climate_t cl;
    hv_climate_init(&cl, &w.clim, 0);
    garden_t g;
    garden_init(&g, 1, 50);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a1\",\"cmd\":\"area_preset\",\"args\":{\"area\":2,\"phase\":\"flower\"}}"), HV_OK);
    CHECK_EQ(cl.cfg.area[1].light_min, 720);
    CHECK_EQ(cl.cfg.area[0].light_min, 1080);
    CHECK_EQ(cl.cfg.outlet[FLO_DEHU].day_set, 550);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a2\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1}}"), HV_OK);
    CHECK(cl.cfg.area[0].enabled && !cl.cfg.area[1].enabled);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a3\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"max_temp_c10\",\"value\":999}}"),
             HV_R_OVER_LIMIT);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a4\",\"cmd\":\"area_set\",\"args\":{\"area\":3,\"key\":\"on\",\"value\":1}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a5\",\"cmd\":\"area_name\",\"args\":{\"area\":2,\"name\":\"Bloom tent\"}}"), HV_OK);
    CHECK(strcmp(cl.cfg.area[1].name, "Bloom tent") == 0);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a6\",\"cmd\":\"area_preset\",\"args\":{\"area\":1,\"phase\":\"bloom\"}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a7\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1,\"x\":1}}"),
             HV_R_BAD_ARGS);

    /* The pump on channel 10 becomes a second flower fan, cycling. */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o1\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":9,\"key\":\"role\",\"value\":\"fan\"}}"),
             HV_OK);
    CHECK_EQ(cl.cfg.outlet[FLO_PUMP].role, HV_ROLE_FAN);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o2\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":9,\"key\":\"fan_mode\",\"value\":\"cycle\"}}"),
             HV_OK);
    CHECK_EQ(cl.cfg.outlet[FLO_PUMP].fan_mode, HV_FAN_CYCLE);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o3\",\"cmd\":\"outlet_name\",\"args\":{\"outlet\":9,\"name\":\"Flower fan 2\"}}"), HV_OK);
    CHECK(strcmp(cl.cfg.outlet[FLO_PUMP].name, "Flower fan 2") == 0);
    /* The veg exhaust follows CO2, with an alarm if it stops drawing power. */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o4\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":4,\"key\":\"reading\",\"value\":\"co2\"}}"),
             HV_OK);
    CHECK_EQ(cl.cfg.outlet[VEG_EXHAUST].reading, HV_READ_CO2);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o5\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":4,\"key\":\"watts_min\",\"value\":20}}"),
             HV_OK);
    CHECK_EQ(cl.cfg.outlet[VEG_EXHAUST].watts_min, 20);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o6\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":2,\"key\":\"mode\",\"value\":\"off\"}}"),
             HV_OK);
    CHECK_EQ(cl.cfg.outlet[VEG_HEATER].mode, HV_MODE_OFF);
    /* Refused: past the limits, a reading a heater can't follow, a name
     * for a number key, an outlet that isn't there, a stray key. */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o7\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":2,\"key\":\"day_set\",\"value\":400}}"),
             HV_R_OVER_LIMIT);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o8\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":2,\"key\":\"reading\",\"value\":\"rh\"}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"o9\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":2,\"key\":\"day_set\",\"value\":\"warm\"}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"oa\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":2,\"key\":\"role\",\"value\":\"toaster\"}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"ob\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":10,\"key\":\"mode\",\"value\":\"on\"}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"oc\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":0,\"key\":\"mode\",\"value\":\"on\"}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"od\",\"cmd\":\"outlet_name\",\"args\":{\"outlet\":1,\"name\":\"\"}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"oe\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":1,\"key\":\"mode\",\"value\":\"on\",\"area\":1}}"),
             HV_R_BAD_ARGS);
    CHECK(strstr(g_reply, "\"oe\"") != NULL);
    /* Rules: over 23 C run the AC, the AC on holds the exhaust off. */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r1\",\"cmd\":\"rule_set\",\"args\":{\"rule\":1,\"outlet\":7,\"action\":\"on\","
                          "\"when\":[{\"src\":\"temp\",\"of\":2,\"op\":\"above\",\"value\":230,\"band\":5}]}}"), HV_OK);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r2\",\"cmd\":\"rule_set\",\"args\":{\"rule\":2,\"on\":true,\"outlet\":4,"
                          "\"action\":\"off\",\"hold_s\":60,\"when\":[{\"src\":\"outlet_on\",\"of\":7,\"op\":\"is\",\"value\":1},"
                          "{\"src\":\"day\",\"of\":1,\"op\":\"is\",\"value\":1},"
                          "{\"src\":\"vpd\",\"of\":1,\"op\":\"below\",\"value\":150,\"band\":10}]}}"), HV_OK);
    CHECK_EQ(cl.cfg.nrules, 2);
    CHECK_EQ(cl.cfg.rule[0].outlet, FLO_AC);
    CHECK_EQ(cl.cfg.rule[0].cond[0].of, 1);
    CHECK_EQ(cl.cfg.rule[0].cond[0].band, 5);
    CHECK_EQ(cl.cfg.rule[1].action, HV_ACT_RULE_OFF);
    CHECK_EQ(cl.cfg.rule[1].nconds, 3);
    CHECK_EQ(cl.cfg.rule[1].hold_s, 60);
    CHECK_EQ(cl.cfg.rule[1].cond[2].src, HV_SRC_VPD);
    /* Refused: past the end, its own state, four conditions, an op that
     * isn't one, a fraction, an outlet that isn't wired. */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r3\",\"cmd\":\"rule_set\",\"args\":{\"rule\":4,\"outlet\":1,\"action\":\"on\","
                          "\"when\":[{\"src\":\"temp\",\"of\":1,\"op\":\"above\",\"value\":230}]}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r4\",\"cmd\":\"rule_set\",\"args\":{\"rule\":3,\"outlet\":1,\"action\":\"on\","
                          "\"when\":[{\"src\":\"outlet_on\",\"of\":1,\"op\":\"is\",\"value\":1}]}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r5\",\"cmd\":\"rule_set\",\"args\":{\"rule\":3,\"outlet\":1,\"action\":\"on\","
                          "\"when\":[{\"src\":\"day\",\"of\":1,\"op\":\"is\",\"value\":1},{\"src\":\"day\",\"of\":1,\"op\":\"is\",\"value\":1},"
                          "{\"src\":\"day\",\"of\":1,\"op\":\"is\",\"value\":1},{\"src\":\"day\",\"of\":1,\"op\":\"is\",\"value\":1}]}}"),
             HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r6\",\"cmd\":\"rule_set\",\"args\":{\"rule\":3,\"outlet\":1,\"action\":\"on\","
                          "\"when\":[{\"src\":\"temp\",\"of\":1,\"op\":\"over\",\"value\":230}]}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r7\",\"cmd\":\"rule_set\",\"args\":{\"rule\":3,\"outlet\":1,\"action\":\"on\","
                          "\"when\":[{\"src\":\"temp\",\"of\":1,\"op\":\"above\",\"value\":23.5}]}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r8\",\"cmd\":\"rule_set\",\"args\":{\"rule\":3,\"outlet\":10,\"action\":\"on\","
                          "\"when\":[{\"src\":\"temp\",\"of\":1,\"op\":\"above\",\"value\":230}]}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cl.cfg.nrules, 2);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"r9\",\"cmd\":\"rule_clear\",\"args\":{\"rule\":1}}"), HV_OK);
    CHECK_EQ(cl.cfg.nrules, 1);
    CHECK_EQ(cl.cfg.rule[0].outlet, VEG_EXHAUST);    /* the second moved up */
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"ra\",\"cmd\":\"rule_clear\",\"args\":{\"rule\":2}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"rb\",\"cmd\":\"area_set\",\"args\":{\"area\":2,\"key\":\"vpd_on\",\"value\":1}}"), HV_OK);
    CHECK(cl.cfg.area[1].vpd_on);
    /* A board with no areas answers rather than crashing. */
    CHECK_EQ(cmd(&g, NULL, "{\"v\":1,\"id\":\"rc\",\"cmd\":\"rule_clear\",\"args\":{\"rule\":1}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, NULL, "{\"v\":1,\"id\":\"of\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, NULL, "{\"v\":1,\"id\":\"og\",\"cmd\":\"outlet_set\",\"args\":{\"outlet\":1,\"key\":\"mode\",\"value\":0}}"),
             HV_R_BAD_ARGS);
}

TEST(plugs_are_resent_refreshed_and_put_right)
{
    hv_plug_cfg_t pc = {.name = "Veg heater", .sw = 0};
    hv_plug_rt_t p;
    hv_plug_init(&p);
    CHECK(hv_plug_due(&p, 100));           /* nothing confirmed: send at once */
    hv_plug_want(&p, true, true);
    char path[96];
    CHECK(hv_plug_set_path(&pc, &p, path, sizeof path) > 0);
    CHECK(strcmp(path, "/rpc/Switch.Set?id=0&on=true&toggle_after=90") == 0);
    hv_plug_sent(&p, 100, true);
    CHECK(!hv_plug_due(&p, 101));
    CHECK(!hv_plug_due(&p, 100 + HV_PLUG_REFRESH_S - 1));
    CHECK(hv_plug_due(&p, 100 + HV_PLUG_REFRESH_S));   /* refresh before the self-off timer runs out */
    CHECK(HV_PLUG_REFRESH_S * 4 < HV_PLUG_WATCHDOG_S);
    hv_plug_want(&p, false, true);
    CHECK(hv_plug_due(&p, 101));           /* a change goes now */
    CHECK(hv_plug_set_path(&pc, &p, path, sizeof path) > 0);
    CHECK(strcmp(path, "/rpc/Switch.Set?id=0&on=false") == 0);   /* no timer on an off */
    hv_plug_sent(&p, 101, true);

    /* No answer: retried with a growing wait, and unreachable after a few. */
    hv_plug_want(&p, true, false);
    CHECK(hv_plug_set_path(&pc, &p, path, sizeof path) > 0);
    CHECK(strcmp(path, "/rpc/Switch.Set?id=0&on=true") == 0);     /* a light keeps no timer */
    hv_plug_sent(&p, 200, false);
    CHECK(!hv_plug_due(&p, 201));
    CHECK(hv_plug_due(&p, 202));
    hv_plug_sent(&p, 202, false);
    hv_plug_sent(&p, 206, false);
    CHECK(!hv_plug_reachable(&p));
    for (int i = 0; i < 10; i++) hv_plug_sent(&p, 300 + i * 40, false);
    CHECK(!hv_plug_due(&p, 660 + HV_PLUG_RETRY_MAX_S - 1));
    CHECK(hv_plug_due(&p, 660 + HV_PLUG_RETRY_MAX_S));
    hv_plug_sent(&p, 700, true);
    CHECK(hv_plug_reachable(&p));

    /* The plug lost power and came back off: sent its state at once. */
    const char *st = "{\"id\":0,\"source\":\"init\",\"output\":false,\"apower\":0.0,\"voltage\":121.4,"
                     "\"aenergy\":{\"total\":12.3,\"by_minute\":[0.0,0.0,0.0],\"minute_ts\":1735600000},"
                     "\"temperature\":{\"tC\":31.2,\"tF\":88.2}}";
    CHECK(hv_plug_status(&p, st, strlen(st)));
    CHECK(hv_plug_disagrees(&p));
    CHECK(hv_plug_due(&p, 701));
    hv_plug_sent(&p, 701, true);
    const char *on = "{\"id\":0,\"output\":true,\"apower\":1480.5}";
    CHECK(hv_plug_status(&p, on, strlen(on)));
    CHECK(!hv_plug_disagrees(&p));
    CHECK(fabsf(p.watts - 1480.5f) < 0.01f);
    CHECK(!hv_plug_status(&p, "{\"id\":0}", 8));          /* no output: not believed */
    CHECK(!hv_plug_status(&p, "<html>401</html>", 16));
    CHECK(p.output);
    CHECK(hv_role_needs_watchdog(HV_ROLE_HEATER) && hv_role_needs_watchdog(HV_ROLE_HUMIDIFIER));
    CHECK(!hv_role_needs_watchdog(HV_ROLE_LIGHT) && !hv_role_needs_watchdog(HV_ROLE_AC));
}

static void climate_payload(const char *name, hv_climate_t *cl, const hv_wiring_t *w, hv_plug_rt_t *plugs,
                            const hv_clim_snap_t *s)
{
    static char buf[32768];
    int n = hv_climate_json(cl, w, plugs, s, buf, sizeof buf);
    CHECK(n > 0);
    if (n > 0) save("harvest.climate", name, buf);
    if (n > 0) CHECK_EQ(hv_climate_json(cl, w, plugs, s, buf, (size_t)n), -1);   /* one byte short: refused, not cut */
}

static void plug_says(hv_plug_rt_t *p, uint32_t now, bool on, float watts)
{
    char st[96];
    snprintf(st, sizeof st, "{\"id\":0,\"output\":%s,\"apower\":%.1f}", on ? "true" : "false", (double)watts);
    hv_plug_sent(p, now, true);
    CHECK(hv_plug_status(p, st, strlen(st)));
}

TEST(climate_reports_for_the_contract)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    w.clim.area[0].enabled = w.clim.area[1].enabled = true;
    hv_area_preset(&w.clim, 1, HV_PHASE_FLOWER);
    w.clim.outlet[VEG_HEATER].watts_min = 400;
    w.clim.outlet[VEG_HEATER].max_on_min = 60;
    w.clim.outlet[FLO_PUMP].mode = HV_MODE_ON;
    static hv_climate_t cl;
    hv_climate_init(&cl, &w.clim, 0);
    hv_plug_rt_t plugs[HV_PLUGS_MAX];
    for (int i = 0; i < HV_PLUGS_MAX; i++) hv_plug_init(&plugs[i]);
    hv_clim_snap_t s = {.now_s = 1000, .minute = 600};
    s.air[0] = (hv_air_reading_t){true, 231, 552, 8120, 2};
    s.air[1] = (hv_air_reading_t){true, 262, 581, -1, 4};
    hv_climate_step(&cl, &s);
    for (int i = 0; i < w.nplugs; i++) plug_says(&plugs[i], 1000, i == 4, i == 4 ? 318.2f : 0.0f);
    climate_payload("two_areas_day", &cl, &w, plugs, &s);
    CHECK(cl.rt[VEG_HEATER].on);                   /* 23.1 is cold for veg */
    CHECK(cl.rt[FLO_PUMP].on);
    /* The same wiring as the board prints it, for the Home Assistant tests
     * (not a contract message, so not .json). */
    static char wj[6144];
    CHECK(hv_wiring_json(&w, wj, sizeof wj) > 0);
    char path[512];
    snprintf(path, sizeof path, "%s/wiring__two_areas.txt", g_dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(wj, f); fclose(f); }

    /* Flower in VPD mode, and Jas's rules: over 23 C run the AC; the AC on
     * holds the pump (a fan here) off; the veg exhaust on CO2 over 1000. */
    CHECK_EQ(hv_area_set(&cl, 1, "vpd_on", 1), HV_OK);
    CHECK_EQ(hv_area_set(&cl, 0, "settle_temp_c10", 5), HV_OK);
    hv_rule_t rs[] = {
        {.on = true, .outlet = FLO_AC, .action = HV_ACT_RULE_ON, .nconds = 1, .cond = {{HV_SRC_TEMP, 1, HV_OP_ABOVE, 230, 5}}},
        {.on = true, .outlet = FLO_PUMP, .action = HV_ACT_RULE_OFF, .nconds = 1, .cond = {{HV_SRC_OUTLET_ON, FLO_AC, HV_OP_IS, 1, 0}}},
        {.on = false, .outlet = VEG_EXHAUST, .action = HV_ACT_RULE_ON, .nconds = 2, .hold_s = 120,
         .cond = {{HV_SRC_CO2, 0, HV_OP_ABOVE, 1000, 50}, {HV_SRC_DAY, 0, HV_OP_IS, 1, 0}}},
    };
    for (int k = 0; k < 3; k++) CHECK_EQ(hv_rule_set(&cl, k, &rs[k]), HV_OK);
    CHECK_EQ(hv_outlet_set(&cl, FLO_PUMP, "mode", HV_MODE_AUTO), HV_OK);   /* by hand would beat the rule */
    for (int m = 0; m < 4; m++) {                  /* a few minutes, for the rates */
        s.now_s += 60;
        hv_climate_step(&cl, &s);
    }
    climate_payload("rules_and_vpd", &cl, &w, plugs, &s);
    CHECK(cl.rt[FLO_AC].on || cl.rt[FLO_AC].why == HV_WHY_MIN_TIME);
    CHECK(cl.rt[FLO_AC].on);
    CHECK(!cl.rt[FLO_PUMP].on);
    CHECK_EQ(cl.rt[FLO_PUMP].rule, 1);

    /* The heater's plug says on but draws nothing: a tripped heater. */
    s.now_s += HV_NO_POWER_GRACE_S;
    hv_climate_step(&cl, &s);
    plug_says(&plugs[1], s.now_s, true, 0.0f);
    CHECK_EQ(hv_outlet_alarms(&cl, VEG_HEATER, plugs[1].watts, s.now_s), HV_ALARM_NO_POWER);
    climate_payload("heater_draws_nothing", &cl, &w, plugs, &s);

    s.now_s += 10;
    s.minute = -1;                                 /* clock lost */
    s.air[1] = (hv_air_reading_t){false, 0, 0, -1, 0};   /* flower's sensor never read */
    hv_plug_sent(&plugs[5], s.now_s, false);
    hv_plug_sent(&plugs[5], s.now_s + 2, false);
    hv_plug_sent(&plugs[5], s.now_s + 6, false);
    hv_plug_init(&plugs[6]);                       /* dehumidifier plug never answered */
    hv_climate_step(&cl, &s);
    climate_payload("no_clock_no_air_plug_unreachable", &cl, &w, plugs, &s);
    CHECK_EQ(cl.rt[FLO_LIGHT].why, HV_WHY_NO_CLOCK);

    static hv_wiring_t none;
    memset(&none, 0, sizeof none);
    strcpy(none.board, "home-2");
    static hv_climate_t empty;
    hv_climate_init(&empty, &none.clim, 0);
    climate_payload("no_areas", &empty, &none, plugs, &s);

    /* The most a board can hold still fits the report buffer and MQTT. */
    static hv_wiring_t full;
    memset(&full, 0, sizeof full);
    strcpy(full.board, "home-3");
    full.clim.nareas = HV_AREAS_MAX;
    full.clim.noutlets = HV_OUTLETS_MAX;
    for (int a = 0; a < HV_AREAS_MAX; a++) {
        full.clim.area[a] = hv_area_new();
        memset(full.clim.area[a].name, 'A', HV_NAME_LEN - 1);   /* the longest names allowed */
        full.clim.area[a].name[HV_NAME_LEN - 2] = (char)('1' + a);
        full.area_air[a] = 1;
    }
    for (int i = 0; i < HV_OUTLETS_MAX; i++) {
        hv_outlet_cfg_t *o = &full.clim.outlet[i];
        memset(o->name, 'O', HV_NAME_LEN - 1);
        o->name[HV_NAME_LEN - 3] = (char)('0' + i / 10);
        o->name[HV_NAME_LEN - 2] = (char)('0' + i % 10);
        o->area = (uint8_t)(i % HV_AREAS_MAX);
        hv_outlet_set_role(o, HV_ROLE_EXHAUST, HV_PHASE_VEG);
        full.outlet_act[i] = (hv_act_t){HV_ACT_PLUG, (uint8_t)(i % HV_PLUGS_MAX)};
    }
    full.clim.nrules = HV_RULES_MAX;
    for (int k = 0; k < HV_RULES_MAX; k++) {
        hv_rule_t *r = &full.clim.rule[k];
        *r = (hv_rule_t){.on = true, .outlet = (uint8_t)k, .action = HV_ACT_RULE_OFF, .nconds = HV_RULE_CONDS,
                         .hold_s = HV_RULE_HOLD_MAX_S};
        for (int q = 0; q < HV_RULE_CONDS; q++) r->cond[q] = (hv_cond_t){HV_SRC_TEMP_RATE, 3, HV_OP_BELOW, -500, 1000};
    }
    static hv_climate_t big;
    hv_climate_init(&big, &full.clim, 0);
    CHECK_EQ(big.cfg.nrules, HV_RULES_MAX);
    CHECK(big.cfg.rule[HV_RULES_MAX - 1].on);
    static char buf[32768];
    int n = hv_climate_json(&big, &full, plugs, &s, buf, sizeof buf);
    CHECK(n > 0 && n < 32768);
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : "build-host/payloads";
    RUN(wiring_names_areas_outlets_and_what_switches_each);
    RUN(wiring_that_could_switch_the_wrong_thing_is_refused_whole);
    RUN(a_rewire_keeps_each_outlets_settings_by_name);
    RUN(home_assistant_sets_up_each_outlet_and_area);
    RUN(plugs_are_resent_refreshed_and_put_right);
    RUN(climate_reports_for_the_contract);
    return DONE();
}
