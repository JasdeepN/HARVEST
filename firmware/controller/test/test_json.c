/* Writes the board's real payloads for many states into a folder, so
 * tools/check_contract.py can check each one against the contract's schemas.
 * Each file is named <schema id>__<case>.json. Also checks the writers never
 * emit broken JSON for odd names or ids. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "hv_json.h"
#include "sim.h"

static const char *g_dir;
static char g_buf[16384];
static const hv_nodes_t *g_nodes;   /* NULL: a board with no sensor nodes */

static void save(const char *schema, const char *name, int n)
{
    CHECK(n > 0);
    if (n <= 0) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s__%s.json", g_dir, schema, name);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fwrite(g_buf, 1, (size_t)n, f);
    fclose(f);
}

static const hv_air_t AIR = {24.5f, 58.2f, 812.0f};
static const hv_air_t NO_AIR = {NAN, NAN, NAN};

static void status(garden_t *g, const char *name, const hv_air_t *air)
{
    save("harvest.status", name, hv_status_json(&g->c, &g->s, g_nodes, air, "home-1", 4242, "0.1.0", g_buf, sizeof g_buf));
}

static void events_of(garden_t *g, const char *prefix)
{
    for (int i = 0; i < g->c.nevents; i++) {
        char name[64];
        snprintf(name, sizeof name, "%s_%d", prefix, i);
        save("harvest.event", name, hv_event_json(&g->c.events[i], g_buf, sizeof g_buf));
    }
}

int main(int argc, char **argv)
{
    g_dir = argc > 1 ? argv[1] : ".";
    garden_t g;

    g_test = "idle";
    garden_init(&g, 4, 60);
    run_for(&g, 5, 0);
    status(&g, "idle", &AIR);
    status(&g, "idle_no_air", &NO_AIR);

    g_test = "dosing";
    garden_init(&g, 4, 10);
    g.c.cfg.max_pumps_at_once = 2;
    run_for(&g, 3, 0);
    status(&g, "dosing_two", &AIR);

    g_test = "soaking_and_lock";
    g.pct_per_s[0] = 0;
    run_for(&g, 3 * 620, 0);
    status(&g, "locked_no_rise", &AIR);
    events_of(&g, "run");

    g_test = "reservoir_low";
    garden_init(&g, 2, 10);
    run_for(&g, 3, 0);
    g.s.res_low[0] = HV_YES;
    run_for(&g, 1, 0);
    status(&g, "reservoir_low", &AIR);
    g.s.res_low[0] = HV_UNKNOWN;
    status(&g, "reservoir_unknown", &AIR);

    g_test = "leak";
    garden_init(&g, 3, 10);
    run_for(&g, 3, 0);
    g.s.leak = HV_YES;
    run_for(&g, 1, 0);
    status(&g, "leak", &AIR);
    g.s.leak = HV_NO;
    run_for(&g, 1, 0);
    status(&g, "leak_latched_dry", &AIR);
    hv_cmd_clear_lock(&g.c, &g.s, -1);
    events_of(&g, "leak");
    g.s.leak_fitted = false;
    status(&g, "no_leak_sensor", &AIR);

    g_test = "stopped";
    garden_init(&g, 2, 10);
    run_for(&g, 3, 0);
    hv_cmd_stop(&g.c, &g.s);
    status(&g, "stopped", &AIR);
    hv_cmd_resume(&g.c);
    g.s.stop_button = true;
    run_for(&g, 1, 0);
    events_of(&g, "stop");

    g_test = "sensor_faults";
    garden_init(&g, 2, 50);
    g.s.sensor[0].ok = false;
    g.s.sensor[1].raw = 0;
    status(&g, "sensor_faults", &AIR);

    g_test = "manifold";
    hv_board_cfg_t b = board_cfg(3);
    for (int i = 0; i < 3; i++) {
        b.zone[i].pump_out = 0;
        b.zone[i].valve_out = (int8_t)(i + 1);
        b.zone[i].reservoir = 1;
    }
    b.nsensors = 4;
    b.sensor[3] = (hv_sensor_cfg_t){HV_SENS_LOAD_CELL, 1500, 2300, 0, 20000, 0, 0};
    b.zone[2].nsensors = 2;
    b.zone[2].sensor[1] = 3;
    garden_start(&g, &b, 10);
    g.s.sensor[3] = (hv_reading_t){.ok = true, .raw = 1700};
    run_for(&g, 3, 1);
    status(&g, "manifold_dosing", &AIR);

    g_test = "full_board";
    hv_board_cfg_t full = board_cfg(HV_ZONES_MAX);
    full.nreservoirs = HV_RESERVOIRS_MAX;
    for (int r = 0; r < HV_RESERVOIRS_MAX; r++) strcpy(full.res[r].name, "Nutrient mix tank long");
    full.nsensors = HV_SENSORS_MAX;
    full.max_pumps_at_once = HV_PUMPS_AT_ONCE_MAX;
    for (int i = 0; i < HV_ZONES_MAX; i++) {
        strcpy(full.zone[i].name, "Nepenthes highland 01");
        full.zone[i].reservoir = (uint8_t)(i % HV_RESERVOIRS_MAX);
    }
    garden_start(&g, &full, 10);
    run_for(&g, 3, 0);
    status(&g, "full_board", &AIR);

    g_test = "nodes";
    garden_init(&g, 2, 50);
    g.c.cfg.zone[0].nsensors = 2;
    g.c.cfg.zone[0].sensor[1] = 1;
    g.c.cfg.zone[1].nsensors = 0;
    g.c.cfg.zone[1].enabled = false;
    g.s.sensor[1].raw = raw_for_pct(0);     /* pulled out: reads bone dry */
    g.s.sensor[0].age_s = 290;
    run_for(&g, 1, 1);
    status(&g, "probes_disagree", &AIR);
    CHECK(strstr(g_buf, "\"probes_disagree\":true") != NULL);
    g.s.sensor[0].age_s = HV_READING_MAX_AGE_S + 1; /* node went quiet */
    status(&g, "node_reading_stale", &AIR);

    g_test = "sensor_nodes";
    {
        /* Three nodes as the board sees them: one reporting, one on a low
         * battery that dropped a repeat, one never heard. */
        static hv_nodes_t n;
        memset(&n, 0, sizeof n);
        n.n = 3;
        n.cfg[0] = (hv_node_cfg_t){.enabled = true, .name = "Bench left", .nprobes = 2, .sensor = {0, 1}};
        n.cfg[1] = (hv_node_cfg_t){.enabled = true, .name = "Tent", .nprobes = 4,
                                   .sensor = {2, 3, HV_NODE_NO_SENSOR, HV_NODE_NO_SENSOR}};
        n.cfg[2] = (hv_node_cfg_t){.enabled = true, .name = "Spare", .nprobes = 1, .sensor = {HV_NODE_NO_SENSOR}};
        for (int i = 0; i < 3; i++) {
            uint8_t mac[6] = {0x40, 0x4c, 0xca, 0, 0, (uint8_t)(i + 1)};
            memcpy(n.cfg[i].mac, mac, 6);
        }
        CHECK(!hv_nodes_sanitize(&n, 4));
        garden_init(&g, 2, 50);
        g.c.cfg.zone[0].nsensors = 2;
        g.c.cfg.zone[0].sensor[1] = 1;
        g.c.cfg.zone[1].nsensors = 2;
        g.c.cfg.zone[1].sensor[0] = 2;
        g.c.cfg.zone[1].sensor[1] = 3;
        g.c.cfg.nsensors = 4;
        for (int k = 2; k < 4; k++) g.c.cfg.sensor[k] = g.c.cfg.sensor[0];
        uint8_t buf[HV_LINK_MAX_LEN];
        hv_link_report_t r = {.seq = 41, .battery_mv = 3950, .temp_c10 = 212, .nprobes = 2, .ok_mask = 3,
                              .raw = {(uint16_t)raw_for_pct(48), (uint16_t)raw_for_pct(52)}};
        int len = hv_link_encode(&r, buf, sizeof buf);
        CHECK_EQ(hv_nodes_rx(&n, n.cfg[0].mac, buf, (size_t)len, g.s.now_s - 120), HV_NODE_RX_TAKEN);
        r = (hv_link_report_t){.seq = 7, .battery_mv = 3420, .temp_c10 = 198, .flags = HV_LINK_F_BATT_LOW,
                               .missed = 3, .nprobes = 4, .ok_mask = 0x3,
                               .raw = {(uint16_t)raw_for_pct(20), (uint16_t)raw_for_pct(24), 0, 0}};
        len = hv_link_encode(&r, buf, sizeof buf);
        CHECK_EQ(hv_nodes_rx(&n, n.cfg[1].mac, buf, (size_t)len, g.s.now_s - 30), HV_NODE_RX_TAKEN);
        CHECK_EQ(hv_nodes_rx(&n, n.cfg[1].mac, buf, (size_t)len, g.s.now_s - 29), HV_NODE_RX_DUPLICATE);
        uint8_t stranger[6] = {0xde, 0xad, 0, 0, 0, 1};
        CHECK_EQ(hv_nodes_rx(&n, stranger, buf, (size_t)len, g.s.now_s), HV_NODE_RX_UNKNOWN);
        hv_nodes_fill(&n, g.s.now_s, &g.s);
        run_for(&g, 1, 1);
        g_nodes = &n;
        status(&g, "sensor_nodes", &AIR);
        g_nodes = NULL;
        CHECK(strstr(g_buf, "\"battery\":\"low\"") != NULL);
        CHECK(strstr(g_buf, "\"heard\":false,\"age_s\":null") != NULL);
        CHECK(strstr(g_buf, "\"probes\":[3,4,null,null]") != NULL);
        CHECK(strstr(g_buf, "\"unpaired_node_msgs\":1") != NULL);
    }

    g_test = "odd_names";
    garden_init(&g, 1, 50);
    strcpy(g.c.cfg.zone[0].name, "a\"b\\c\n");   /* came in by a path that skipped the checks */
    status(&g, "odd_name_sanitized", &AIR);
    CHECK(strstr(g_buf, "a_b_c_") != NULL);

    g_test = "replies";
    for (int r = HV_OK; r <= HV_R_DAILY_CAP; r++) {
        char name[32];
        snprintf(name, sizeof name, "%s", hv_reason_str((hv_reason_t)r));
        save("reply", name, hv_reply_json("ha-1735000000.42", (hv_reason_t)r, g_buf, sizeof g_buf));
    }
    CHECK_EQ(hv_reply_json("bad\"id", HV_OK, g_buf, sizeof g_buf), -1);
    CHECK_EQ(hv_reply_json("", HV_OK, g_buf, sizeof g_buf), -1);
    CHECK_EQ(hv_reply_json("0123456789012345678901234567890123456", HV_OK, g_buf, sizeof g_buf), -1);

    g_test = "small_buffer";
    garden_init(&g, 4, 50);
    char tiny[64];
    CHECK_EQ(hv_status_json(&g.c, &g.s, NULL, &AIR, "home-1", 1, "0.1.0", tiny, sizeof tiny), -1);

    return DONE();
}
