/* Battery sensor nodes from the controller's side: the radio message, pairing,
 * repeats and replays, and a node's readings reaching the watering logic. */
#include <string.h>

#include "check.h"
#include "hv_link.h"
#include "hv_nodes.h"
#include "sim.h"

static const uint8_t MAC_A[6] = {0x40, 0x4c, 0xca, 0x01, 0x02, 0x03};
static const uint8_t MAC_B[6] = {0x40, 0x4c, 0xca, 0x0a, 0x0b, 0x0c};

static hv_link_report_t report(uint32_t seq, int nprobes, int raw)
{
    hv_link_report_t r = {.seq = seq, .battery_mv = 3900, .temp_c10 = 215, .nprobes = (uint8_t)nprobes};
    for (int k = 0; k < nprobes; k++) {
        r.raw[k] = (uint16_t)raw;
        r.ok_mask |= (uint8_t)(1u << k);
    }
    return r;
}

static hv_node_rx_t send(hv_nodes_t *n, const uint8_t *mac, const hv_link_report_t *r, uint32_t now)
{
    uint8_t buf[HV_LINK_MAX_LEN];
    int len = hv_link_encode(r, buf, sizeof buf);
    CHECK(len > 0);
    return hv_nodes_rx(n, mac, buf, (size_t)len, now);
}

/* Node A has 2 probes feeding sensor slots 1 and 2 (index 0 and 1). */
static void one_node(hv_nodes_t *n)
{
    memset(n, 0, sizeof *n);
    n->n = 1;
    n->cfg[0] = (hv_node_cfg_t){.enabled = true, .name = "Bench left", .nprobes = 2, .sensor = {0, 1}};
    memcpy(n->cfg[0].mac, MAC_A, 6);
}

TEST(the_message_layout_is_fixed)
{
    hv_link_report_t r = {.seq = 0x01020304, .battery_mv = 3700, .temp_c10 = -25, .flags = HV_LINK_F_BATT_LOW,
                          .missed = 2, .nprobes = 2, .ok_mask = 0x1, .raw = {0x1234, 0xbeef}};
    uint8_t want[] = {'H', 'N', 1, 1, 0x04, 0x03, 0x02, 0x01, 0x74, 0x0e, 0xe7, 0xff, 0x01, 2, 2, 0x01,
                      0x34, 0x12, 0xef, 0xbe};
    uint8_t buf[HV_LINK_MAX_LEN];
    CHECK_EQ(hv_link_encode(&r, buf, sizeof buf), (int)sizeof want);
    CHECK(memcmp(buf, want, sizeof want) == 0);
    hv_link_report_t back;
    CHECK_EQ(hv_link_decode(want, sizeof want, &back), HV_LINK_OK);
    CHECK_EQ(back.seq, 0x01020304);
    CHECK_EQ(back.temp_c10, -25);
    CHECK_EQ(back.battery_mv, 3700);
    CHECK_EQ(back.missed, 2);
    CHECK_EQ(back.raw[1], 0xbeef);
    CHECK_EQ(back.ok_mask, 1);
}

TEST(every_probe_count_round_trips)
{
    for (int np = 1; np <= HV_LINK_PROBES_MAX; np++) {
        hv_link_report_t r = report(0xfffffff0u + (uint32_t)np, np, 0);
        r.temp_c10 = HV_LINK_TEMP_UNKNOWN;
        for (int k = 0; k < np; k++) r.raw[k] = (uint16_t)(65535 - k * 1000);
        uint8_t buf[HV_LINK_MAX_LEN];
        int len = hv_link_encode(&r, buf, sizeof buf);
        CHECK_EQ(len, HV_LINK_HDR_LEN + 2 * np);
        hv_link_report_t back;
        CHECK_EQ(hv_link_decode(buf, (size_t)len, &back), HV_LINK_OK);
        CHECK(memcmp(&back, &r, sizeof r) == 0);
    }
}

TEST(broken_messages_are_refused)
{
    hv_link_report_t r = report(7, 3, 12000);
    uint8_t good[HV_LINK_MAX_LEN], b[HV_LINK_MAX_LEN + 1];
    int len = hv_link_encode(&r, good, sizeof good);
    hv_link_report_t out;
#define TRY(edit, n, want) do { memcpy(b, good, (size_t)len); edit; CHECK_EQ(hv_link_decode(b, (size_t)(n), &out), want); } while (0)
    TRY((void)0, len, HV_LINK_OK);
    TRY((void)0, 10, HV_LINK_E_LENGTH);
    TRY((void)0, len - 1, HV_LINK_E_LENGTH);                 /* a probe cut off */
    TRY(b[len] = 0, len + 1, HV_LINK_E_LENGTH);              /* trailing byte */
    TRY(b[0] = 'X', len, HV_LINK_E_MAGIC);
    TRY(b[2] = 2, len, HV_LINK_E_VERSION);
    TRY(b[3] = 9, len, HV_LINK_E_TYPE);
    TRY(b[14] = 0, HV_LINK_HDR_LEN, HV_LINK_E_PROBES);
    TRY(b[14] = 9, HV_LINK_HDR_LEN + 18, HV_LINK_E_PROBES);
    TRY(b[12] = 0x80, len, HV_LINK_E_FLAGS);
    TRY(b[15] = 0x0f, len, HV_LINK_E_FLAGS);                 /* ok bit for a 4th probe it doesn't have */
#undef TRY
    uint8_t small[HV_LINK_HDR_LEN + 5];
    CHECK_EQ(hv_link_encode(&r, small, sizeof small), -1);
    r.nprobes = 0;
    CHECK_EQ(hv_link_encode(&r, good, sizeof good), -1);
    r.nprobes = 9;
    CHECK_EQ(hv_link_encode(&r, good, sizeof good), -1);
    r = report(7, 2, 1);
    r.ok_mask = 0x4;
    CHECK_EQ(hv_link_encode(&r, good, sizeof good), -1);
    r.ok_mask = 0;
    r.flags = 0x40;
    CHECK_EQ(hv_link_encode(&r, good, sizeof good), -1);
}

TEST(only_paired_nodes_are_heard)
{
    hv_nodes_t n;
    one_node(&n);
    hv_link_report_t r = report(1, 2, 15000);
    CHECK_EQ(send(&n, MAC_B, &r, 100), HV_NODE_RX_UNKNOWN);
    CHECK_EQ(n.unknown, 1);
    CHECK(!n.rt[0].heard);
    n.cfg[0].enabled = false;
    CHECK_EQ(send(&n, MAC_A, &r, 100), HV_NODE_RX_UNKNOWN);
    n.cfg[0].enabled = true;
    CHECK_EQ(send(&n, MAC_A, &r, 100), HV_NODE_RX_TAKEN);
    r = report(2, 3, 15000);                                   /* firmware with a third probe */
    CHECK_EQ(send(&n, MAC_A, &r, 101), HV_NODE_RX_BAD);
    CHECK_EQ(n.rt[0].rejected, 1);
    CHECK_EQ(n.rt[0].last.seq, 1);
}

TEST(repeats_and_replays_are_dropped)
{
    hv_nodes_t n;
    one_node(&n);
    hv_link_report_t dry = report(10, 2, 19000), wet = report(11, 2, 9000);
    CHECK_EQ(send(&n, MAC_A, &dry, 100), HV_NODE_RX_TAKEN);
    CHECK_EQ(send(&n, MAC_A, &dry, 101), HV_NODE_RX_DUPLICATE);   /* sent again after a lost ack */
    CHECK_EQ(send(&n, MAC_A, &wet, 400), HV_NODE_RX_TAKEN);
    CHECK_EQ(send(&n, MAC_A, &dry, 410), HV_NODE_RX_DUPLICATE);   /* an old dry report played back */
    CHECK_EQ(n.rt[0].dupes, 2);
    CHECK_EQ(n.rt[0].last.raw[0], 9000);
    CHECK_EQ(n.rt[0].rx_s, 400);
}

TEST(readings_reach_their_sensor_slots_with_their_age)
{
    hv_nodes_t n;
    one_node(&n);
    n.cfg[0].sensor[0] = 2;                       /* probe 1 feeds slot 3, probe 2 unused */
    n.cfg[0].sensor[1] = HV_NODE_NO_SENSOR;
    hv_snapshot_t s;
    memset(&s, 0, sizeof s);
    for (int k = 0; k < 4; k++) s.sensor[k] = (hv_reading_t){.ok = true, .raw = 5555, .temp_c10 = 1};
    hv_nodes_fill(&n, 50, &s);
    CHECK(!s.sensor[2].ok);                       /* not heard since boot */
    hv_link_report_t r = report(3, 2, 14321);
    r.ok_mask = 0x1;
    send(&n, MAC_A, &r, 100);
    hv_nodes_fill(&n, 160, &s);
    CHECK(s.sensor[2].ok);
    CHECK_EQ(s.sensor[2].raw, 14321);
    CHECK_EQ(s.sensor[2].age_s, 60);
    CHECK_EQ(s.sensor[2].temp_c10, 215);
    CHECK_EQ(s.sensor[0].raw, 5555);              /* wired probes untouched */
    CHECK_EQ(s.sensor[1].raw, 5555);
    r = report(4, 2, 14000);
    r.ok_mask = 0x2;                              /* the node flagged probe 1 noisy */
    r.temp_c10 = HV_LINK_TEMP_UNKNOWN;
    send(&n, MAC_A, &r, 200);
    hv_nodes_fill(&n, 200, &s);
    CHECK(!s.sensor[2].ok);
    CHECK_EQ(s.sensor[2].temp_c10, HV_TEMP_UNKNOWN);
}

TEST(a_bad_node_table_switches_nodes_off)
{
    hv_nodes_t n;
    memset(&n, 0, sizeof n);
    n.n = 6;
    for (int i = 0; i < 6; i++) {
        n.cfg[i] = (hv_node_cfg_t){.enabled = true, .nprobes = 1, .sensor = {(uint8_t)i}};
        memcpy(n.cfg[i].mac, MAC_A, 6);
        n.cfg[i].mac[5] = (uint8_t)i;
    }
    memcpy(n.cfg[1].mac, n.cfg[0].mac, 6);        /* same MAC as node 1 */
    memset(n.cfg[2].mac, 0, 6);                   /* no MAC */
    n.cfg[3].sensor[0] = 0;                       /* slot 1 already fed by node 1 */
    n.cfg[4].sensor[0] = 8;                       /* past the board's 8 sensors */
    n.cfg[5].nprobes = 2;                         /* one probe listed twice */
    n.cfg[5].sensor[1] = 5;
    CHECK(hv_nodes_sanitize(&n, 8));
    CHECK(n.cfg[0].enabled);
    for (int i = 1; i < 6; i++) CHECK(!n.cfg[i].enabled);
    CHECK(!hv_nodes_sanitize(&n, 8));             /* settled */
    n.cfg[5] = (hv_node_cfg_t){.enabled = true, .nprobes = 9};
    memcpy(n.cfg[5].mac, MAC_B, 6);
    CHECK(hv_nodes_sanitize(&n, 8));
    CHECK(!n.cfg[5].enabled);
}

TEST(battery_levels)
{
    hv_link_report_t r = report(1, 1, 1);
    r.battery_mv = 3900;
    CHECK_EQ(hv_node_batt(&r), HV_BATT_OK);
    r.battery_mv = HV_NODE_BATT_LOW_MV - 1;
    CHECK_EQ(hv_node_batt(&r), HV_BATT_LOW);
    r.battery_mv = HV_NODE_BATT_CRITICAL_MV - 1;
    CHECK_EQ(hv_node_batt(&r), HV_BATT_CRITICAL);
    r.battery_mv = 4100;
    r.flags = HV_LINK_F_BATT_CRITICAL;            /* the node's own judgement wins */
    CHECK_EQ(hv_node_batt(&r), HV_BATT_CRITICAL);
    r.flags = HV_LINK_F_BATT_LOW;                 /* a node set up for another cell type */
    CHECK_EQ(hv_node_batt(&r), HV_BATT_LOW);
}

/* The whole path: a node's reports drive the watering of one pot. */
static void node_step(garden_t *g, hv_nodes_t *n, int seconds)
{
    for (int t = 0; t < seconds; t++) {
        hv_nodes_fill(n, g->s.now_s, &g->s);
        run_for(g, 1, 1);
    }
}

TEST(a_nodes_reports_water_the_pot_and_a_replay_cannot)
{
    garden_t g;
    garden_init(&g, 1, 10);
    hv_nodes_t n;
    one_node(&n);
    n.cfg[0].nprobes = 1;
    hv_nodes_fill(&n, g.s.now_s, &g.s);
    node_step(&g, &n, 60);
    CHECK_EQ(g.water_s[0], 0);                    /* no report yet: no watering */

    hv_link_report_t dry = report(100, 1, raw_for_pct(10));
    CHECK_EQ(send(&n, MAC_A, &dry, g.s.now_s), HV_NODE_RX_TAKEN);
    node_step(&g, &n, 30);
    CHECK_EQ(g.water_s[0], 10);                   /* one dose */

    hv_link_report_t wet = report(101, 1, raw_for_pct(60));
    send(&n, MAC_A, &wet, g.s.now_s);
    node_step(&g, &n, 700);
    CHECK_EQ(g.c.p.no_rise_count[0], 0);

    send(&n, MAC_A, &dry, g.s.now_s);             /* the old dry report, recorded and sent again */
    node_step(&g, &n, 60);
    CHECK_EQ(g.water_s[0], 10);                   /* no second dose */

    node_step(&g, &n, HV_READING_MAX_AGE_S);      /* node goes quiet: its reading ages out */
    CHECK(!g.s.sensor[0].ok || g.s.sensor[0].age_s > HV_READING_MAX_AGE_S);
    CHECK_EQ(hv_zone_pct(&g.c, &g.s, 0), -1);

    hv_nodes_init(&n);                            /* controller reboot: nothing old is trusted */
    hv_nodes_fill(&n, g.s.now_s, &g.s);
    CHECK(!g.s.sensor[0].ok);
}

int main(void)
{
    RUN(the_message_layout_is_fixed);
    RUN(every_probe_count_round_trips);
    RUN(broken_messages_are_refused);
    RUN(only_paired_nodes_are_heard);
    RUN(repeats_and_replays_are_dropped);
    RUN(readings_reach_their_sensor_slots_with_their_age);
    RUN(a_bad_node_table_switches_nodes_off);
    RUN(battery_levels);
    RUN(a_nodes_reports_water_the_pot_and_a_replay_cannot);
    return DONE();
}
