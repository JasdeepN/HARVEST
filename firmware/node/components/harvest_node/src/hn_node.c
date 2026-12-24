#include "hn_node.h"

#include <string.h>

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

bool hn_cfg_sanitize(hn_cfg_t *c)
{
    hn_cfg_t before = *c;
    c->nprobes = (uint8_t)clampi(c->nprobes, 1, HV_LINK_PROBES_MAX);
    c->samples = (uint8_t)clampi(c->samples, 1, HN_SAMPLES_MAX);
    if (c->rail_hi <= c->rail_lo) {
        c->rail_lo = 0;
        c->rail_hi = UINT16_MAX;
    }
    /* Reports must come well inside the controller's 15-minute reading age,
     * or every reading would count as missing. */
    c->report_s = (uint16_t)clampi(c->report_s, 30, 600);
    c->backoff_s = (uint16_t)clampi(c->backoff_s, c->report_s, 3600);
    c->tries = (uint8_t)clampi(c->tries, 1, 5);
    c->channel = (uint8_t)clampi(c->channel, HN_CHANNEL_MIN, HN_CHANNEL_MAX);
    if (c->batt_critical_mv >= c->batt_low_mv) {
        c->batt_critical_mv = (uint16_t)(c->batt_low_mv - 100);
    }
    if (c->batt_recover_mv <= c->batt_critical_mv) {
        c->batt_recover_mv = (uint16_t)(c->batt_critical_mv + 100);
    }
    c->critical_sleep_s = (uint32_t)clampi((int)c->critical_sleep_s, c->report_s, 86400);
    return memcmp(&before, c, sizeof before) != 0;
}

hn_probe_t hn_probe(const hn_cfg_t *cfg, const int *samples, int n)
{
    hn_probe_t p = {0};
    int v[HN_SAMPLES_MAX];
    int m = 0;
    for (int i = 0; i < n && i < HN_SAMPLES_MAX; i++) {
        if (samples[i] >= 0) {
            int x = samples[i] > UINT16_MAX ? UINT16_MAX : samples[i];
            int j = m++;
            while (j > 0 && v[j - 1] > x) {   /* insertion sort: at most 31 values */
                v[j] = v[j - 1];
                j--;
            }
            v[j] = x;
        }
    }
    if (m == 0 || 2 * m < n) {
        return p;
    }
    p.raw = (uint16_t)(m % 2 ? v[m / 2] : (v[m / 2 - 1] + v[m / 2]) / 2);
    p.spread = (uint16_t)(v[(3 * m) / 4] - v[m / 4]);
    p.ok = p.raw > cfg->rail_lo && p.raw < cfg->rail_hi && p.spread <= cfg->max_spread;
    return p;
}

void hn_cold_boot(const hn_cfg_t *cfg, hn_rtc_t *rtc, uint32_t flash_block)
{
    memset(rtc, 0, sizeof *rtc);
    rtc->magic = HN_RTC_MAGIC;
    rtc->saved_block = flash_block + 1;
    rtc->seq = rtc->saved_block * HN_SEQ_BLOCK - 1;   /* the first report uses the block's first number */
    rtc->channel = cfg->channel;
    rtc->cold_boot = true;
    rtc->block_unsaved = true;
}

uint8_t hn_battery(const hn_cfg_t *cfg, hn_rtc_t *rtc, int mv)
{
    if (mv >= 0) {
        if (mv < cfg->batt_critical_mv) {
            rtc->critical = true;
        } else if (mv >= cfg->batt_recover_mv) {
            rtc->critical = false;
        }
    }
    if (rtc->critical) {
        return HV_LINK_F_BATT_CRITICAL | HV_LINK_F_BATT_LOW;
    }
    return mv >= 0 && mv < cfg->batt_low_mv ? HV_LINK_F_BATT_LOW : 0;
}

/* Take the next sequence number. Its block goes to flash first, so the
 * number can't be used again after a battery change. */
static void next_seq(hn_rtc_t *rtc, const hn_io_t *io)
{
    rtc->seq++;
    if (rtc->seq >= (rtc->saved_block + 1) * HN_SEQ_BLOCK) {
        rtc->saved_block++;
        rtc->block_unsaved = true;
    }
    if (rtc->block_unsaved && io->save_seq_block(io->ctx, rtc->saved_block)) {
        rtc->block_unsaved = false;
    }
}

static bool deliver(const hn_cfg_t *cfg, hn_rtc_t *rtc, const hn_io_t *io, const uint8_t *buf, size_t len)
{
    for (int t = 0; t < cfg->tries; t++) {
        if (io->send(io->ctx, rtc->channel, buf, len)) {
            return true;
        }
    }
    /* The controller may have moved: its channel follows the Wi-Fi router.
     * One try on each other channel, starting next to the old one. */
    for (int k = 1; k < HN_CHANNEL_MAX; k++) {
        uint8_t ch = (uint8_t)((rtc->channel - 1 + k) % HN_CHANNEL_MAX + 1);
        if (io->send(io->ctx, ch, buf, len)) {
            rtc->channel = ch;
            return true;
        }
    }
    return false;
}

uint32_t hn_wake(const hn_cfg_t *cfg, hn_rtc_t *rtc, const hn_io_t *io)
{
    hv_link_report_t r;
    memset(&r, 0, sizeof r);
    int mv = io->read_battery_mv(io->ctx);
    r.flags = hn_battery(cfg, rtc, mv);
    r.battery_mv = (uint16_t)(mv < 0 ? 0 : mv > UINT16_MAX ? UINT16_MAX : mv);

    /* Samples are taken round-robin, so a slow drift during the burst
     * reaches every probe alike rather than the last one most. */
    static int samples[HV_LINK_PROBES_MAX][HN_SAMPLES_MAX];
    io->probes_power(io->ctx, true);
    io->delay_ms(io->ctx, cfg->settle_ms);
    for (int s = 0; s < cfg->samples; s++) {
        for (int k = 0; k < cfg->nprobes; k++) {
            samples[k][s] = io->read_probe(io->ctx, k);
        }
    }
    io->probes_power(io->ctx, false);
    r.nprobes = cfg->nprobes;
    for (int k = 0; k < cfg->nprobes; k++) {
        hn_probe_t p = hn_probe(cfg, samples[k], cfg->samples);
        r.raw[k] = p.raw;
        if (p.ok) {
            r.ok_mask |= (uint8_t)(1u << k);
        }
    }
    r.temp_c10 = io->read_temp_c10(io->ctx);
    if (rtc->cold_boot) {
        r.flags |= HV_LINK_F_COLD_BOOT;
    }
    r.missed = rtc->missed;

    next_seq(rtc, io);
    r.seq = rtc->seq;
    uint8_t buf[HV_LINK_MAX_LEN];
    int len = hv_link_encode(&r, buf, sizeof buf);
    bool sent = len > 0 && deliver(cfg, rtc, io, buf, (size_t)len);
    if (sent) {
        rtc->missed = 0;
        rtc->cold_boot = false;
    } else if (rtc->missed < UINT8_MAX) {
        rtc->missed++;
    }

    uint32_t every = rtc->critical ? cfg->critical_sleep_s
                     : rtc->missed >= HN_MISSED_BACKOFF ? cfg->backoff_s : cfg->report_s;
    uint32_t awake_s = io->awake_ms(io->ctx) / 1000;
    return awake_s + 10 >= every ? 10 : every - awake_s;
}
