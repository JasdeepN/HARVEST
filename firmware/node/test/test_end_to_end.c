/* A node's wake, through the radio bytes, into the controller's watering
 * logic: the two firmwares built together on the PC. */
#include "check.h"
#include "fake.h"
#include "hv_nodes.h"
#include "sim.h"

static const uint8_t NODE_MAC[6] = {0x40, 0x4c, 0xca, 0x11, 0x22, 0x33};

typedef struct {
    garden_t g;
    hv_nodes_t n;
    hn_cfg_t ncfg;
    hn_rtc_t rtc;
    fake_t f;
} bench_t;

static void bench_init(bench_t *b, int start_pct)
{
    memset(b, 0, sizeof *b);
    garden_init(&b->g, 1, start_pct);
    b->n.n = 1;
    b->n.cfg[0] = (hv_node_cfg_t){.enabled = true, .name = "Bench", .nprobes = 2, .sensor = {0, HV_NODE_NO_SENSOR}};
    memcpy(b->n.cfg[0].mac, NODE_MAC, 6);
    CHECK(!hv_nodes_sanitize(&b->n, b->g.c.cfg.nsensors));
    b->ncfg = test_cfg(2);
    fake_init(&b->f, 2);
    b->f.base[0] = raw_for_pct(start_pct);
}

/* The node wakes; whatever it got through is handed to the controller. */
static hv_node_rx_t node_wakes(bench_t *b)
{
    int before = b->f.delivered[0];
    wake(&b->ncfg, &b->rtc, &b->f);
    if (b->f.delivered[0] == before) return HV_NODE_RX_BAD;
    return hv_nodes_rx(&b->n, NODE_MAC, b->f.last[0], b->f.last_len[0], b->g.s.now_s);
}

/* The controller runs; the node's probe follows the soil when it next wakes. */
static void controller_runs(bench_t *b, int seconds)
{
    for (int t = 0; t < seconds; t++) {
        hv_nodes_fill(&b->n, b->g.s.now_s, &b->g.s);
        run_for(&b->g, 1, 1);
    }
    b->f.base[0] = raw_for_pct(b->g.pct[0]);
}

TEST(a_dry_pot_on_a_node_gets_watered_once_and_judged_on_a_later_report)
{
    bench_t b;
    bench_init(&b, 10);
    b.g.pct_per_s[0] = 3;
    controller_runs(&b, 30);
    CHECK_EQ(b.g.water_s[0], 0);                  /* nothing heard yet: no watering */
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    controller_runs(&b, 300);
    CHECK_EQ(b.g.water_s[0], 10);
    controller_runs(&b, 400);                     /* soak over, node asleep: still waiting */
    CHECK_EQ(b.g.c.rt[0].state, HV_Z_SOAKING);
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    controller_runs(&b, 1);
    CHECK_EQ(b.g.c.rt[0].state, HV_Z_IDLE);
    CHECK_EQ(b.g.c.p.no_rise_count[0], 0);
    CHECK_EQ(hv_zone_pct(&b.g.c, &b.g.s, 0), 40);
}

TEST(after_a_battery_change_the_node_is_heard_and_an_old_report_is_not)
{
    bench_t b;
    bench_init(&b, 10);
    b.g.pct_per_s[0] = 5;
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    uint8_t recorded[HV_LINK_MAX_LEN];            /* someone records the dry report */
    size_t recorded_len = b.f.last_len[0];
    memcpy(recorded, b.f.last[0], recorded_len);
    controller_runs(&b, 700);
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);   /* now 60% */
    controller_runs(&b, 1);
    CHECK_EQ(b.g.water_s[0], 10);

    memset(&b.rtc, 0, sizeof b.rtc);              /* battery changed */
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);   /* heard straight away */
    CHECK_EQ(hv_nodes_rx(&b.n, NODE_MAC, recorded, recorded_len, b.g.s.now_s), HV_NODE_RX_DUPLICATE);
    controller_runs(&b, 600);
    CHECK_EQ(b.g.water_s[0], 10);                 /* no second dose from the old dry report */
}

TEST(a_probe_the_node_flags_never_waters)
{
    bench_t b;
    bench_init(&b, 10);
    b.f.noisy_probe = 0;                          /* loose wire on the pot's probe */
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    controller_runs(&b, 600);
    CHECK_EQ(b.g.water_s[0], 0);
    CHECK(!b.g.s.sensor[0].ok);
}

TEST(a_node_that_loses_the_controller_stops_its_pot_watering)
{
    bench_t b;
    bench_init(&b, 40);
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    b.f.peer_ch[0] = 0;                   /* out of range */
    b.f.base[0] = raw_for_pct(10);                /* the pot dries meanwhile */
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(node_wakes(&b), HV_NODE_RX_BAD);
        controller_runs(&b, 300);
        b.f.base[0] = raw_for_pct(10);
    }
    CHECK_EQ(b.g.water_s[0], 0);                  /* last reading was wet, then it aged out */
    CHECK_EQ(hv_zone_pct(&b.g.c, &b.g.s, 0), -1);
    b.f.peer_ch[0] = 3;                   /* back, on another channel */
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    CHECK_EQ(b.n.rt[0].last.missed, 4);
    controller_runs(&b, 2);
    CHECK(b.g.water_s[0] > 0);
}

TEST(the_pot_still_waters_when_the_gateway_wifi_and_ark_are_gone)
{
    bench_t b;
    bench_init(&b, 10);
    b.ncfg.npeers = 2;                            /* the node reports to the controller and a gateway */
    b.f.peer_ch[1] = 0;                           /* the gateway (and with it Ark) is gone */
    b.g.pct_per_s[0] = 3;
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    controller_runs(&b, 300);
    CHECK_EQ(b.g.water_s[0], 10);                 /* watered on what the controller heard itself */
    CHECK_EQ(node_wakes(&b), HV_NODE_RX_TAKEN);
    CHECK_EQ(b.n.rt[0].last.missed, 0);           /* the gateway's misses aren't the controller's */
    CHECK(b.rtc.missed[1] >= 2);
}

int main(void)
{
    RUN(a_dry_pot_on_a_node_gets_watered_once_and_judged_on_a_later_report);
    RUN(after_a_battery_change_the_node_is_heard_and_an_old_report_is_not);
    RUN(a_probe_the_node_flags_never_waters);
    RUN(a_node_that_loses_the_controller_stops_its_pot_watering);
    RUN(the_pot_still_waters_when_the_gateway_wifi_and_ark_are_gone);
    return DONE();
}
