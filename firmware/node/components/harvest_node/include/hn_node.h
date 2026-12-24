/* What a battery sensor node does each time it wakes, as plain C.
 *
 * The node only measures and reports. Each wake it powers its probes, takes
 * a burst of quick samples from each and keeps the median, reads the mix
 * temperature and its battery, sends one report to the controller and goes
 * back to deep sleep. Every watering decision stays on the controller.
 *
 * The hardware is reached only through hn_io_t, so the host tests can run
 * whole wakes with a fake radio, probes and battery. main/main.c fills
 * hn_io_t in with the real ESP-IDF calls.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_link.h"

#define HN_SAMPLES_MAX   31
#define HN_CHANNEL_MIN   1
#define HN_CHANNEL_MAX   13
/* Sequence numbers are reserved in blocks kept in flash, so a battery change
 * never reuses one (the controller drops a report whose number isn't newer).
 * One flash write per block: about a day at one report every 5 minutes. */
#define HN_SEQ_BLOCK     256u
#define HN_MISSED_BACKOFF 6       /* missed reports in a row before waking less often */

typedef struct {
    uint8_t  nprobes;            /* 1..HV_LINK_PROBES_MAX */
    uint8_t  samples;            /* per probe per wake, 1..HN_SAMPLES_MAX; odd is best */
    uint16_t rail_lo, rail_hi;   /* a median at or past these is an unplugged or shorted probe */
    uint16_t max_spread;         /* middle-half spread above this is a noisy probe or loose wire */
    uint16_t settle_ms;          /* probe warm-up after power on */
    uint16_t report_s;           /* normal wake interval */
    uint16_t backoff_s;          /* wake interval once the controller has been unreachable a while */
    uint16_t batt_low_mv, batt_critical_mv, batt_recover_mv;
    uint32_t critical_sleep_s;   /* wake interval on a critical battery, to protect the cell */
    uint8_t  channel;            /* the controller's Wi-Fi channel to try first */
    uint8_t  tries;              /* sends on the known channel before searching the others */
} hn_cfg_t;

/* Kept in RTC memory across deep sleep; lost when the battery is changed. */
typedef struct {
    uint32_t magic;              /* HN_RTC_MAGIC once set up */
    uint32_t seq;                /* last sequence number used */
    uint32_t saved_block;        /* the block number in flash */
    uint8_t  channel;            /* where the controller was last found */
    uint8_t  missed;             /* reports in a row that got no ack */
    bool     critical;           /* battery critical, until it recovers past batt_recover_mv */
    bool     cold_boot;          /* the next report is the first since power-on */
    bool     block_unsaved;      /* a flash write failed: try again next wake */
} hn_rtc_t;

#define HN_RTC_MAGIC 0x48564e31u   /* "HVN1" */

typedef struct {
    void *ctx;
    void (*probes_power)(void *ctx, bool on);
    void (*delay_ms)(void *ctx, uint32_t ms);
    int (*read_probe)(void *ctx, int probe);              /* one raw sample, or -1 */
    int16_t (*read_temp_c10)(void *ctx);                  /* or HV_LINK_TEMP_UNKNOWN */
    int (*read_battery_mv)(void *ctx);                    /* or -1 */
    bool (*save_seq_block)(void *ctx, uint32_t block);   /* to flash; false if the write failed */
    bool (*send)(void *ctx, uint8_t channel, const uint8_t *buf, size_t len);  /* true = acked */
    uint32_t (*awake_ms)(void *ctx);                      /* time since this wake began */
} hn_io_t;

typedef struct {
    uint16_t raw;
    uint16_t spread;
    bool     ok;
} hn_probe_t;

/* Clamp a config to what works; returns true if anything changed. */
bool hn_cfg_sanitize(hn_cfg_t *cfg);

/* Median and middle-half spread of one probe's samples; -1 samples are failed
 * reads and are left out. Not ok with fewer than half the samples good, a
 * median at a rail, or a spread past max_spread. */
hn_probe_t hn_probe(const hn_cfg_t *cfg, const int *samples, int n);

/* After power-on: start numbering past every number used before, from the
 * block number read from flash (0 if none). The new block is written before
 * the first report. */
void hn_cold_boot(const hn_cfg_t *cfg, hn_rtc_t *rtc, uint32_t flash_block);

/* Battery flags for the report, with the critical latch. A failed read (-1)
 * leaves the latch as it was and reports 0 mV. */
uint8_t hn_battery(const hn_cfg_t *cfg, hn_rtc_t *rtc, int mv);

/* One whole wake. Returns the seconds to sleep. */
uint32_t hn_wake(const hn_cfg_t *cfg, hn_rtc_t *rtc, const hn_io_t *io);
