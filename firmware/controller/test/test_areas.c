/* Grow areas and smart plugs around the climate logic: the bench wiring that
 * says which plug runs which device, the commands Home Assistant tunes an
 * area with, the plug bookkeeping (resend, self-off timer, a plug that came
 * back in the wrong state), and the climate report, written to a folder for
 * the contract check. */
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

/* Two tents: veg on plugs (light, heater, humidifier, exhaust) and the
 * board's channel 9 (a 12 V fan); flower with its own sensor and plugs. */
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
    "\"areas\":[{\"name\":\"Veg\",\"air\":1,\"devices\":{\"light\":{\"plug\":1},\"heater\":{\"plug\":2},"
    "\"humidifier\":{\"plug\":3},\"exhaust\":{\"plug\":4},\"fan\":{\"out\":9}}},"
    "{\"name\":\"Flower\",\"air\":2,\"devices\":{\"light\":{\"plug\":5},\"ac\":{\"plug\":6},\"dehumidifier\":{\"plug\":7}}}]}";

static bool apply(hv_wiring_t *w, const char *json) { return hv_wiring_apply(w, json, strlen(json), g_note, sizeof g_note); }

/* WIRING with one piece of text swapped, to break it on purpose. */
static bool apply_swapped(hv_wiring_t *w, const char *from, const char *to)
{
    static char buf[4096];
    const char *at = strstr(WIRING, from);
    CHECK(at != NULL);
    if (!at) return true;
    snprintf(buf, sizeof buf, "%.*s%s%s", (int)(at - WIRING), WIRING, to, at + strlen(from));
    return apply(w, buf);
}

TEST(wiring_names_areas_their_sensors_and_what_switches_each_device)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    if (g_note[0]) printf("  note: %s\n", g_note);
    CHECK_EQ(w.clim.nareas, 2);
    CHECK_EQ(w.nplugs, 7);
    CHECK_EQ(w.area_air[1], 2);
    CHECK_EQ(w.area_dev[0][HV_DEV_FAN].kind, HV_ACT_OUT);
    CHECK_EQ(w.area_dev[0][HV_DEV_FAN].idx, 8);
    CHECK_EQ(w.area_dev[1][HV_DEV_DEHUMIDIFIER].idx, 6);
    CHECK_EQ(w.plug[6].sw, 1);
    CHECK_EQ(w.clim.area[0].fitted, (1 << HV_DEV_LIGHT) | (1 << HV_DEV_HEATER) | (1 << HV_DEV_HUMIDIFIER) |
                                        (1 << HV_DEV_EXHAUST) | (1 << HV_DEV_FAN));
    CHECK(!w.clim.area[0].enabled);   /* a new area starts off */
    CHECK_EQ(w.zone_area[1], 1);

    /* What the board prints reads back to the same wiring. */
    static char out[4096];
    CHECK(hv_wiring_json(&w, out, sizeof out) > 0);
    static hv_wiring_t again;
    memset(&again, 0, sizeof again);
    CHECK(apply(&again, out));
    CHECK(memcmp(again.area_dev, w.area_dev, sizeof w.area_dev) == 0);
    CHECK(memcmp(again.plug, w.plug, sizeof w.plug) == 0);
    CHECK(memcmp(again.zone_area, w.zone_area, sizeof w.zone_area) == 0);
    CHECK(strstr(out, "\"fan\":{\"out\":9}") != NULL);
}

TEST(wiring_that_could_switch_the_wrong_thing_is_refused_whole)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    hv_wiring_t before = w;
    struct { const char *from, *to, *why; } bad[] = {
        {"\"exhaust\":{\"plug\":4}", "\"exhaust\":{\"plug\":1}", "one plug for two devices"},
        {"\"fan\":{\"out\":9}", "\"fan\":{\"out\":1}", "a fan on a pump's channel"},
        {"\"fan\":{\"out\":9}", "\"fan\":{\"out\":3}", "a fan on a valve's channel"},
        {"\"fan\":{\"out\":9}", "\"fan\":{\"plug\":8}", "a plug that isn't listed"},
        {"\"fan\":{\"out\":9}", "\"fan\":{\"out\":9,\"plug\":3}", "two ways at once"},
        {"\"fan\":{\"out\":9}", "\"fans\":{\"out\":9}", "a device it doesn't know"},
        {"\"air\":2", "\"air\":1", "two areas on one air sensor"},
        {"\"air\":2", "\"air\":3", "an air sensor that doesn't exist"},
        {"\"area\":2", "\"area\":3", "a zone in an area that doesn't exist"},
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

TEST(a_rewire_keeps_each_areas_tuning_and_an_old_wiring_still_loads)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    w.clim.area[1].enabled = true;
    w.clim.area[1].day_rh = 42;
    CHECK(apply_swapped(&w, "\"dehumidifier\":{\"plug\":7}", "\"dehumidifier\":{\"plug\":7},\"fan\":{\"out\":10}"));
    CHECK(w.clim.area[1].enabled);
    CHECK_EQ(w.clim.area[1].day_rh, 42);
    CHECK(w.clim.area[1].fitted & (1 << HV_DEV_FAN));
    /* The wiring from before areas existed: no areas, no plugs. */
    const char *old = "{\"v\":1,\"board\":\"home-1\",\"max_pumps_at_once\":1,\"reservoirs\":[\"Water\"],"
                      "\"sensors\":[{\"type\":\"capacitive\",\"valid\":[200,26000]}],"
                      "\"zones\":[{\"name\":\"Plant 1\",\"reservoir\":1,\"pump\":1,\"sensors\":[1]}],\"nodes\":[]}";
    CHECK(apply(&w, old));
    CHECK_EQ(w.clim.nareas, 0);
    CHECK_EQ(w.nplugs, 0);
    CHECK_EQ(w.zone_area[0], -1);
}

static hv_reason_t cmd(garden_t *g, hv_climate_t *cl, const char *json)
{
    hv_cmd_result_t r = hv_cmd_handle(&g->c, cl, &g->s, json, strlen(json), g_reply, sizeof g_reply);
    CHECK(r.reply);
    return r.reason;
}

TEST(home_assistant_tunes_one_area_without_touching_the_other)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    hv_climate_t cl;
    hv_climate_init(&cl, &w.clim, 0);
    garden_t g;
    garden_init(&g, 1, 50);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a1\",\"cmd\":\"area_preset\",\"args\":{\"area\":2,\"phase\":\"flower\"}}"), HV_OK);
    CHECK_EQ(cl.cfg.area[1].light_min, 720);
    CHECK_EQ(cl.cfg.area[0].light_min, 1080);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a2\",\"cmd\":\"area_set\",\"args\":{\"area\":2,\"key\":\"night_rh\",\"value\":40}}"), HV_OK);
    CHECK_EQ(cl.cfg.area[1].night_rh, 40);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a3\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1}}"), HV_OK);
    CHECK(cl.cfg.area[0].enabled && !cl.cfg.area[1].enabled);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a4\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"max_temp_c10\",\"value\":999}}"),
             HV_R_OVER_LIMIT);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a5\",\"cmd\":\"area_set\",\"args\":{\"area\":3,\"key\":\"on\",\"value\":1}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a6\",\"cmd\":\"area_name\",\"args\":{\"area\":2,\"name\":\"Bloom tent\"}}"), HV_OK);
    CHECK(strcmp(cl.cfg.area[1].name, "Bloom tent") == 0);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a7\",\"cmd\":\"area_preset\",\"args\":{\"area\":1,\"phase\":\"bloom\"}}"), HV_R_BAD_ARGS);
    CHECK_EQ(cmd(&g, &cl, "{\"v\":1,\"id\":\"a8\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1,\"x\":1}}"),
             HV_R_BAD_ARGS);
    /* A board with no areas answers rather than crashing. */
    CHECK_EQ(cmd(&g, NULL, "{\"v\":1,\"id\":\"a9\",\"cmd\":\"area_set\",\"args\":{\"area\":1,\"key\":\"on\",\"value\":1}}"), HV_R_BAD_ARGS);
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
    CHECK(hv_dev_needs_watchdog(HV_DEV_HEATER) && hv_dev_needs_watchdog(HV_DEV_HUMIDIFIER));
    CHECK(!hv_dev_needs_watchdog(HV_DEV_LIGHT));
}

static void climate_payload(const char *name, hv_climate_t *cl, const hv_wiring_t *w, hv_plug_rt_t *plugs,
                            const hv_clim_snap_t *s)
{
    static char buf[8192];
    float co2[HV_AREAS_MAX] = {812, NAN, NAN, NAN};
    int n = hv_climate_json(cl, w, plugs, s, co2, buf, sizeof buf);
    CHECK(n > 0);
    if (n > 0) save("harvest.climate", name, buf);
    if (n > 0) CHECK_EQ(hv_climate_json(cl, w, plugs, s, co2, buf, (size_t)n), -1);   /* one byte short: refused, not cut */
}

TEST(climate_reports_for_the_contract)
{
    static hv_wiring_t w;
    memset(&w, 0, sizeof w);
    CHECK(apply(&w, WIRING));
    w.clim.area[0].enabled = w.clim.area[1].enabled = true;
    hv_area_preset(&w.clim.area[1], HV_PHASE_FLOWER);
    hv_climate_t cl;
    hv_climate_init(&cl, &w.clim, 0);
    hv_plug_rt_t plugs[HV_PLUGS_MAX];
    for (int i = 0; i < HV_PLUGS_MAX; i++) hv_plug_init(&plugs[i]);
    hv_clim_snap_t s = {.now_s = 1000, .minute = 600};
    s.air[0] = (hv_air_reading_t){true, 231, 552, 2};
    s.air[1] = (hv_air_reading_t){true, 262, 581, 4};
    hv_climate_step(&cl, &s);
    for (int i = 0; i < w.nplugs; i++) {
        hv_plug_sent(&plugs[i], 1000, true);
        const char *st = i == 4 ? "{\"id\":0,\"output\":true,\"apower\":318.2}" : "{\"id\":0,\"output\":false,\"apower\":0}";
        hv_plug_status(&plugs[i], st, strlen(st));
    }
    climate_payload("two_areas_day", &cl, &w, plugs, &s);
    /* The same wiring as the board prints it, for the Home Assistant tests
     * (not a contract message, so not .json). */
    static char wj[4096];
    CHECK(hv_wiring_json(&w, wj, sizeof wj) > 0);
    char path[512];
    snprintf(path, sizeof path, "%s/wiring__two_areas.txt", g_dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) { fputs(wj, f); fclose(f); }
    CHECK(cl.rt[0].dev[HV_DEV_HEATER].on);         /* 23.1 is cold for veg */

    s.now_s += 10;
    s.minute = -1;                                 /* clock lost */
    s.air[1] = (hv_air_reading_t){false, 0, 0, 0};  /* flower's sensor never read */
    hv_plug_sent(&plugs[5], 1010, false);
    hv_plug_sent(&plugs[5], 1012, false);
    hv_plug_sent(&plugs[5], 1016, false);
    hv_plug_init(&plugs[6]);                       /* dehumidifier plug never answered */
    hv_climate_step(&cl, &s);
    climate_payload("no_clock_no_air_plug_unreachable", &cl, &w, plugs, &s);
    CHECK_EQ(cl.rt[1].dev[HV_DEV_LIGHT].why, HV_WHY_NO_CLOCK);

    static hv_wiring_t none;
    memset(&none, 0, sizeof none);
    strcpy(none.board, "home-2");
    hv_climate_t empty;
    hv_climate_init(&empty, &none.clim, 0);
    climate_payload("no_areas", &empty, &none, plugs, &s);
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : "build-host/payloads";
    RUN(wiring_names_areas_their_sensors_and_what_switches_each_device);
    RUN(wiring_that_could_switch_the_wrong_thing_is_refused_whole);
    RUN(a_rewire_keeps_each_areas_tuning_and_an_old_wiring_still_loads);
    RUN(home_assistant_tunes_one_area_without_touching_the_other);
    RUN(plugs_are_resent_refreshed_and_put_right);
    RUN(climate_reports_for_the_contract);
    return DONE();
}
