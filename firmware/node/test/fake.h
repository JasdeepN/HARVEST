/* A fake node board for the host tests: probes, a thermometer, a battery,
 * flash, and its peers (controller, gateway) somewhere on the air. */
#pragma once
#include <string.h>

#include "hn_node.h"

typedef struct {
    int      base[HV_LINK_PROBES_MAX];      /* true raw value of each probe */
    int      spike_every;                   /* every Nth sample of probe 0 is a wild value (0 = never) */
    int      noisy_probe;                   /* -1, or a probe whose samples swing widely */
    int      fail_reads[HV_LINK_PROBES_MAX];/* failed reads left for each probe */
    int16_t  temp_c10;
    int      battery_mv;
    uint32_t flash_block;
    bool     flash_broken;
    int      flash_writes;
    int      peer_ch[HN_PEERS_MAX];         /* each peer's channel; 0 = that peer is off */
    int      sends, sends_on[HN_CHANNEL_MAX + 1], sends_to[HN_PEERS_MAX];
    uint8_t  last[HN_PEERS_MAX][HV_LINK_MAX_LEN];
    size_t   last_len[HN_PEERS_MAX];
    int      delivered[HN_PEERS_MAX];
    bool     powered;
    int      reads_unpowered;
    int      reads_unsettled;               /* reads before the probes had warmed up */
    uint32_t settle_needed_ms;
    uint32_t settled_ms, awake;
    int      nread[HV_LINK_PROBES_MAX];     /* samples taken from each probe */
} fake_t;

static void f_power(void *c, bool on) { ((fake_t *)c)->powered = on; if (on) ((fake_t *)c)->settled_ms = 0; }
static void f_delay(void *c, uint32_t ms) { ((fake_t *)c)->settled_ms += ms; ((fake_t *)c)->awake += ms; }
static int f_probe(void *c, int k)
{
    fake_t *f = c;
    f->awake += 2;
    if (!f->powered) { f->reads_unpowered++; return 0; }
    if (f->settled_ms < f->settle_needed_ms) f->reads_unsettled++;
    if (f->fail_reads[k] > 0) { f->fail_reads[k]--; return -1; }
    int n = f->nread[k]++;
    if (k == f->noisy_probe) return f->base[k] + ((n % 2) ? 3000 : -3000);
    if (k == 0 && f->spike_every && n % f->spike_every == 0) return 32000;
    return f->base[k] + (n % 5) - 2;   /* a little ordinary noise */
}
static int16_t f_temp(void *c) { return ((fake_t *)c)->temp_c10; }
static int f_batt(void *c) { return ((fake_t *)c)->battery_mv; }
static bool f_save(void *c, uint32_t b)
{
    fake_t *f = c;
    if (f->flash_broken) return false;
    f->flash_block = b;
    f->flash_writes++;
    return true;
}
static bool f_send(void *c, int peer, uint8_t ch, const uint8_t *buf, size_t len)
{
    fake_t *f = c;
    f->sends++;
    f->sends_on[ch]++;
    f->sends_to[peer]++;
    f->awake += 3;
    if (peer < 0 || peer >= HN_PEERS_MAX || f->peer_ch[peer] != ch) return false;
    memcpy(f->last[peer], buf, len);
    f->last_len[peer] = len;
    f->delivered[peer]++;
    return true;
}
static uint32_t f_awake(void *c) { return ((fake_t *)c)->awake; }

static hn_io_t fake_io(fake_t *f)
{
    return (hn_io_t){f, f_power, f_delay, f_probe, f_temp, f_batt, f_save, f_send, f_awake};
}

static hn_cfg_t test_cfg(int nprobes)
{
    hn_cfg_t c = {.nprobes = (uint8_t)nprobes, .samples = 15, .rail_lo = 200, .rail_hi = 26000,
                  .max_spread = 400, .settle_ms = 150, .report_s = 300, .backoff_s = 900,
                  .batt_low_mv = 3500, .batt_critical_mv = 3300, .batt_recover_mv = 3450,
                  .critical_sleep_s = 21600, .channel = 6, .tries = 3, .npeers = 1};
    hn_cfg_sanitize(&c);
    return c;
}

static void fake_init(fake_t *f, int nprobes)
{
    memset(f, 0, sizeof *f);
    for (int k = 0; k < nprobes; k++) f->base[k] = 12000 + 1000 * k;
    f->noisy_probe = -1;
    f->temp_c10 = 213;
    f->battery_mv = 3950;
    f->peer_ch[0] = 6;
    f->peer_ch[1] = 6;
    f->settle_needed_ms = 150;
}

/* One wake from power-on onwards, as main.c does it. */
static uint32_t wake(const hn_cfg_t *c, hn_rtc_t *rtc, fake_t *f)
{
    if (rtc->magic != HN_RTC_MAGIC) hn_cold_boot(c, rtc, f->flash_block);
    f->awake = 0;
    hn_io_t io = fake_io(f);
    return hn_wake(c, rtc, &io);
}
