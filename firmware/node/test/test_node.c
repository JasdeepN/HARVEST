/* The sensor node's wake, run on the PC against a fake board. */
#include "check.h"
#include "fake.h"

static hv_link_report_t report_to(const fake_t *f, int peer)
{
    hv_link_report_t r;
    memset(&r, 0, sizeof r);
    CHECK_EQ(hv_link_decode(f->last[peer], f->last_len[peer], &r), HV_LINK_OK);
    return r;
}

static hv_link_report_t last_report(const fake_t *f) { return report_to(f, 0); }

TEST(the_median_ignores_spikes)
{
    hn_cfg_t c = test_cfg(1);
    int s[15];
    for (int i = 0; i < 15; i++) s[i] = 10000 + i % 3;
    s[2] = 32000;                     /* a wild sample */
    s[9] = 0;                         /* and one at the rail */
    s[11] = 31000;
    hn_probe_t p = hn_probe(&c, s, 15);
    CHECK(p.ok);
    CHECK(p.raw >= 10000 && p.raw <= 10002);
    CHECK(p.spread <= 2);
}

TEST(bad_probes_are_flagged_not_hidden)
{
    hn_cfg_t c = test_cfg(1);
    int s[15];
    for (int i = 0; i < 15; i++) s[i] = (i % 2) ? 14000 : 9000;    /* loose wire: swinging */
    CHECK(!hn_probe(&c, s, 15).ok);
    for (int i = 0; i < 15; i++) s[i] = 100 + i % 3;                /* unplugged: at the bottom rail */
    CHECK(!hn_probe(&c, s, 15).ok);
    for (int i = 0; i < 15; i++) s[i] = 26500;                      /* shorted: at the top */
    CHECK(!hn_probe(&c, s, 15).ok);
    for (int i = 0; i < 15; i++) s[i] = i < 8 ? -1 : 12000;         /* most reads failed */
    CHECK(!hn_probe(&c, s, 15).ok);
    for (int i = 0; i < 15; i++) s[i] = i < 7 ? -1 : 12000;         /* a few failed: the rest count */
    hn_probe_t p = hn_probe(&c, s, 15);
    CHECK(p.ok);
    CHECK_EQ(p.raw, 12000);
    CHECK(!hn_probe(&c, s, 0).ok);
}

TEST(a_wake_reports_every_probe_and_powers_them_only_while_reading)
{
    hn_cfg_t c = test_cfg(4);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 4);
    f.spike_every = 5;                             /* every 5th sample of probe 1 is wild */
    f.noisy_probe = 3;
    uint32_t sleep = wake(&c, &rtc, &f);
    CHECK_EQ(f.delivered[0], 1);
    CHECK_EQ(f.reads_unpowered, 0);
    CHECK_EQ(f.reads_unsettled, 0);
    CHECK(!f.powered);
    hv_link_report_t r = last_report(&f);
    CHECK_EQ(r.nprobes, 4);
    for (int k = 0; k < 3; k++) {
        CHECK(r.raw[k] >= f.base[k] - 2 && r.raw[k] <= f.base[k] + 2);
    }
    CHECK_EQ(r.ok_mask, 0x7);                      /* probe 4 swings: flagged */
    CHECK_EQ(r.temp_c10, 213);
    CHECK_EQ(r.battery_mv, 3950);
    CHECK_EQ(r.flags, HV_LINK_F_COLD_BOOT);
    CHECK(sleep <= 300 && sleep >= 299);
    wake(&c, &rtc, &f);
    CHECK_EQ(last_report(&f).flags, 0);            /* cold boot only once */
}

TEST(sequence_numbers_never_repeat_across_a_battery_change)
{
    hn_cfg_t c = test_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    uint32_t prev = 0, highest = 0;
    for (int i = 0; i < 600; i++) {
        wake(&c, &rtc, &f);
        uint32_t seq = last_report(&f).seq;
        if (i) CHECK(seq > prev);
        prev = highest = seq;
    }
    CHECK(f.flash_writes <= 4);                    /* a block at a time, not every wake */
    memset(&rtc, 0, sizeof rtc);                   /* battery out: RTC memory gone */
    wake(&c, &rtc, &f);
    hv_link_report_t r = last_report(&f);
    CHECK(r.seq > highest);
    CHECK(r.flags & HV_LINK_F_COLD_BOOT);
    memset(&rtc, 0, sizeof rtc);                   /* and again right away */
    wake(&c, &rtc, &f);
    CHECK(last_report(&f).seq > r.seq);
}

TEST(a_failed_flash_write_is_tried_again)
{
    hn_cfg_t c = test_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    f.flash_broken = true;
    wake(&c, &rtc, &f);
    CHECK_EQ(f.delivered[0], 1);                      /* still reports */
    CHECK(rtc.block_unsaved);
    f.flash_broken = false;
    wake(&c, &rtc, &f);
    CHECK(!rtc.block_unsaved);
    CHECK_EQ(f.flash_block, rtc.saved_block);
}

TEST(it_finds_the_controller_on_a_new_channel_and_stays_there)
{
    hn_cfg_t c = test_cfg(2);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 2);
    wake(&c, &rtc, &f);
    CHECK_EQ(f.sends, 1);
    f.peer_ch[0] = 11;                     /* the router moved channels */
    f.sends = 0;
    wake(&c, &rtc, &f);
    CHECK_EQ(f.delivered[0], 2);
    CHECK_EQ(rtc.channel[0], 11);
    CHECK_EQ(f.sends_on[6], 1 + 3);                /* 3 tries on the old one, then 7, 8, 9, 10, 11 */
    CHECK_EQ(f.sends, 8);
    f.sends = 0;
    wake(&c, &rtc, &f);
    CHECK_EQ(f.sends, 1);                          /* straight to 11 next time */
    f.peer_ch[0] = 1;                      /* the search wraps past 13 */
    wake(&c, &rtc, &f);
    CHECK_EQ(rtc.channel[0], 1);
}

TEST(controller_unreachable_counts_misses_and_backs_off)
{
    hn_cfg_t c = test_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    f.peer_ch[0] = 0;
    uint32_t sleep = 0;
    for (int i = 0; i < HN_MISSED_BACKOFF - 1; i++) {
        CHECK(wake(&c, &rtc, &f) <= 300);
    }
    sleep = wake(&c, &rtc, &f);
    CHECK(sleep > 300 && sleep <= 900);            /* waking less often to save the cell */
    CHECK_EQ(f.sends, HN_MISSED_BACKOFF * (3 + 12));
    f.peer_ch[0] = 6;
    sleep = wake(&c, &rtc, &f);
    hv_link_report_t r = last_report(&f);
    CHECK_EQ(r.missed, HN_MISSED_BACKOFF);     /* the controller learns how many it missed */
    CHECK(r.flags & HV_LINK_F_COLD_BOOT);          /* first report since power-on still says so */
    CHECK(sleep <= 300);
    wake(&c, &rtc, &f);
    CHECK_EQ(last_report(&f).missed, 0);
    rtc.missed[0] = 254;
    f.peer_ch[0] = 0;
    wake(&c, &rtc, &f);
    wake(&c, &rtc, &f);
    CHECK_EQ(rtc.missed[0], 255);                     /* saturates, never wraps to 0 */
}

TEST(battery_low_then_critical_with_hysteresis)
{
    hn_cfg_t c = test_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    f.battery_mv = 3450;
    CHECK(wake(&c, &rtc, &f) <= 300);
    CHECK_EQ(last_report(&f).flags & ~HV_LINK_F_COLD_BOOT, HV_LINK_F_BATT_LOW);
    f.battery_mv = 3250;
    CHECK(wake(&c, &rtc, &f) > 20000);             /* sleeps hours to protect the cell */
    CHECK(last_report(&f).flags & HV_LINK_F_BATT_CRITICAL);
    f.battery_mv = 3400;                           /* rested cell bounces back a little */
    CHECK(wake(&c, &rtc, &f) > 20000);
    CHECK(last_report(&f).flags & HV_LINK_F_BATT_CRITICAL);
    f.battery_mv = -1;                             /* a failed read keeps the latch */
    CHECK(wake(&c, &rtc, &f) > 20000);
    CHECK_EQ(last_report(&f).battery_mv, 0);
    f.battery_mv = 4100;                           /* charged */
    CHECK(wake(&c, &rtc, &f) <= 300);
    CHECK_EQ(last_report(&f).flags, 0);
}

TEST(sleep_takes_off_the_time_spent_awake)
{
    hn_cfg_t c = test_cfg(8);
    c.samples = 31;
    c.settle_ms = 5000;
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 8);
    uint32_t sleep = wake(&c, &rtc, &f);
    CHECK_EQ(sleep, 300 - f.awake / 1000);
    CHECK(f.awake / 1000 >= 5);
}

TEST(config_is_kept_inside_what_works)
{
    hn_cfg_t c = test_cfg(1);
    c.report_s = 1200;                             /* past the controller's 15-minute age limit */
    c.samples = 0;
    c.nprobes = 12;
    c.channel = 14;
    c.npeers = 3;
    c.batt_critical_mv = 3600;                     /* above low */
    CHECK(hn_cfg_sanitize(&c));
    CHECK(c.report_s <= 600);
    CHECK_EQ(c.samples, 1);
    CHECK_EQ(c.nprobes, HV_LINK_PROBES_MAX);
    CHECK_EQ(c.channel, 13);
    CHECK_EQ(c.npeers, HN_PEERS_MAX);
    CHECK(c.batt_critical_mv < c.batt_low_mv);
    CHECK(c.batt_recover_mv > c.batt_critical_mv);
    CHECK(!hn_cfg_sanitize(&c));
}

/* ---- two receivers: the controller (peer 0) and the gateway (peer 1) ---- */

static hn_cfg_t two_peer_cfg(int nprobes)
{
    hn_cfg_t c = test_cfg(nprobes);
    c.npeers = 2;
    CHECK(!hn_cfg_sanitize(&c));
    return c;
}

TEST(both_peers_get_the_same_readings_under_one_sequence_number)
{
    hn_cfg_t c = two_peer_cfg(3);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 3);
    CHECK(wake(&c, &rtc, &f) <= 300);
    CHECK_EQ(f.delivered[0], 1);
    CHECK_EQ(f.delivered[1], 1);
    CHECK_EQ(f.sends, 2);                          /* one send each, nothing wasted */
    hv_link_report_t a = report_to(&f, 0), g = report_to(&f, 1);
    CHECK_EQ(a.seq, g.seq);
    CHECK_EQ(a.nprobes, 3);
    CHECK_EQ(g.nprobes, 3);
    for (int k = 0; k < 3; k++) CHECK_EQ(a.raw[k], g.raw[k]);
    CHECK_EQ(a.ok_mask, g.ok_mask);
    CHECK_EQ(a.temp_c10, g.temp_c10);
    CHECK_EQ(a.battery_mv, g.battery_mv);
    CHECK(a.flags & HV_LINK_F_COLD_BOOT);
    CHECK(g.flags & HV_LINK_F_COLD_BOOT);
    wake(&c, &rtc, &f);
    CHECK(report_to(&f, 1).seq > g.seq);
    CHECK_EQ(report_to(&f, 0).flags, 0);
    CHECK_EQ(report_to(&f, 1).flags, 0);
}

TEST(a_gateway_that_is_down_doesnt_slow_the_controller)
{
    hn_cfg_t c = two_peer_cfg(2);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 2);
    wake(&c, &rtc, &f);
    f.peer_ch[1] = 0;                              /* gateway unplugged */
    for (int i = 0; i < 10; i++) {
        CHECK(wake(&c, &rtc, &f) <= 300);          /* the controller still hears it: no back-off */
        CHECK_EQ(report_to(&f, 0).missed, 0);
    }
    CHECK_EQ(f.delivered[0], 11);
    CHECK_EQ(rtc.missed[1], 10);
    f.peer_ch[1] = 6;                              /* gateway back */
    wake(&c, &rtc, &f);
    CHECK_EQ(report_to(&f, 1).missed, 10);         /* it learns what it missed */
    CHECK_EQ(report_to(&f, 0).missed, 0);
    CHECK_EQ(rtc.missed[1], 0);
}

TEST(a_controller_that_is_down_doesnt_stop_the_readings_reaching_the_gateway)
{
    hn_cfg_t c = two_peer_cfg(2);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 2);
    f.peer_ch[0] = 0;                              /* no pump hardware at all */
    for (int i = 0; i < 10; i++) CHECK(wake(&c, &rtc, &f) <= 300);
    CHECK_EQ(f.delivered[1], 10);
    CHECK_EQ(f.delivered[0], 0);
    hv_link_report_t g = report_to(&f, 1);
    CHECK_EQ(g.flags & HV_LINK_F_COLD_BOOT, 0);    /* the gateway had the first one */
    f.peer_ch[0] = 6;                              /* the controller is plugged in later */
    wake(&c, &rtc, &f);
    hv_link_report_t a = report_to(&f, 0);
    CHECK(a.flags & HV_LINK_F_COLD_BOOT);          /* still news to the controller */
    CHECK_EQ(a.missed, 10);
    CHECK_EQ(report_to(&f, 1).flags & HV_LINK_F_COLD_BOOT, 0);
}

TEST(only_when_both_peers_are_gone_does_the_node_wake_less_often)
{
    hn_cfg_t c = two_peer_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    f.peer_ch[0] = 0;
    f.peer_ch[1] = 0;
    for (int i = 0; i < HN_MISSED_BACKOFF - 1; i++) CHECK(wake(&c, &rtc, &f) <= 300);
    uint32_t sleep = wake(&c, &rtc, &f);
    CHECK(sleep > 300 && sleep <= 900);
    f.peer_ch[1] = 6;                              /* one comes back: normal reports again */
    CHECK(wake(&c, &rtc, &f) <= 300);
    CHECK_EQ(report_to(&f, 1).missed, HN_MISSED_BACKOFF);
    CHECK_EQ(rtc.missed[0], HN_MISSED_BACKOFF + 1);
}

TEST(a_peer_that_moved_with_the_router_is_found_where_the_other_answered)
{
    hn_cfg_t c = two_peer_cfg(1);
    hn_rtc_t rtc = {0};
    fake_t f;
    fake_init(&f, 1);
    wake(&c, &rtc, &f);
    f.peer_ch[0] = 11;                             /* the router moved: both follow it */
    f.peer_ch[1] = 11;
    memset(f.sends_to, 0, sizeof f.sends_to);
    wake(&c, &rtc, &f);
    CHECK_EQ(f.sends_to[0], 3 + 5);                /* the controller is searched for: 6 x3, then 7..11 */
    CHECK_EQ(f.sends_to[1], 3 + 1);                /* the gateway is tried on 11 straight after */
    CHECK_EQ(rtc.channel[0], 11);
    CHECK_EQ(rtc.channel[1], 11);
    f.peer_ch[1] = 2;                              /* a gateway on a channel of its own is still found */
    wake(&c, &rtc, &f);
    CHECK_EQ(rtc.channel[1], 2);
    CHECK_EQ(f.delivered[1], 3);
}

int main(void)
{
    RUN(the_median_ignores_spikes);
    RUN(bad_probes_are_flagged_not_hidden);
    RUN(a_wake_reports_every_probe_and_powers_them_only_while_reading);
    RUN(sequence_numbers_never_repeat_across_a_battery_change);
    RUN(a_failed_flash_write_is_tried_again);
    RUN(it_finds_the_controller_on_a_new_channel_and_stays_there);
    RUN(controller_unreachable_counts_misses_and_backs_off);
    RUN(battery_low_then_critical_with_hysteresis);
    RUN(sleep_takes_off_the_time_spent_awake);
    RUN(config_is_kept_inside_what_works);
    RUN(both_peers_get_the_same_readings_under_one_sequence_number);
    RUN(a_gateway_that_is_down_doesnt_slow_the_controller);
    RUN(a_controller_that_is_down_doesnt_stop_the_readings_reaching_the_gateway);
    RUN(only_when_both_peers_are_gone_does_the_node_wake_less_often);
    RUN(a_peer_that_moved_with_the_router_is_found_where_the_other_answered);
    return DONE();
}
