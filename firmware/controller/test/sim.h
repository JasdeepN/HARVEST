/* A small garden for the tests: reservoirs, zones with sensors, a clock,
 * and a soil model where each second a zone's pump and valve are both on
 * adds a little water to that zone. */
#pragma once
#include <string.h>
#include "hv_ctrl.h"

/* Capacitive calibration used throughout: 20000 raw at the dry point, 8000
 * at the wet point, readings valid from 1000 to 26000. */
#define CAL_DRY 20000
#define CAL_WET 8000

static int raw_for_pct(int pct) { return CAL_DRY - (CAL_DRY - CAL_WET) * pct / 100; }

static hv_zone_cfg_t zone_cfg(int i)
{
    hv_zone_cfg_t z;
    memset(&z, 0, sizeof z);
    z.enabled = true;
    strcpy(z.name, "Pot");
    z.reservoir = 0;
    z.pump_out = (int8_t)i;     /* one pump per zone unless a test builds a manifold */
    z.valve_out = -1;
    z.nsensors = 1;
    z.sensor[0] = (uint8_t)i;
    z.water_below_pct = 30;
    z.dose_s = 10;
    z.soak_s = 600;
    z.max_doses_day = 6;
    z.no_rise_limit = 3;
    z.min_rise_pct = 3;
    z.disagree_pct = 25;
    return z;
}

static hv_board_cfg_t board_cfg(int nzones)
{
    hv_board_cfg_t b;
    memset(&b, 0, sizeof b);
    b.nzones = (uint8_t)nzones;
    b.nreservoirs = 2;
    strcpy(b.res[0].name, "RODI");
    strcpy(b.res[1].name, "Tap");
    b.nsensors = (uint8_t)nzones;
    b.max_pumps_at_once = 1;
    for (int i = 0; i < nzones; i++) {
        b.zone[i] = zone_cfg(i);
        b.sensor[i] = (hv_sensor_cfg_t){.type = HV_SENS_CAPACITIVE, .cal_dry = CAL_DRY, .cal_wet = CAL_WET,
                                        .valid_min = 1000, .valid_max = 26000};
    }
    return b;
}

typedef struct {
    hv_ctrl_t     c;
    hv_snapshot_t s;
    int           pct[HV_SENSORS_MAX];          /* true moisture at each sensor */
    int           pct_per_s[HV_ZONES_MAX];      /* 0 = the water goes nowhere (empty line) */
    int           water_s[HV_ZONES_MAX];        /* seconds each zone really got water */
    int           max_pumps_at_once;
    int           wrong_water;                  /* seconds a zone got water while its reservoir was low */
} garden_t;

static void sense(garden_t *g)
{
    for (int k = 0; k < g->c.cfg.nsensors; k++) {
        g->s.sensor[k].ok = true;
        g->s.sensor[k].raw = raw_for_pct(g->pct[k]);
    }
}

static void garden_start(garden_t *g, const hv_board_cfg_t *b, int start_pct)
{
    memset(g, 0, sizeof *g);
    for (int k = 0; k < HV_SENSORS_MAX; k++) g->pct[k] = start_pct;
    for (int i = 0; i < HV_ZONES_MAX; i++) g->pct_per_s[i] = 1;
    g->s.now_s = 1000;
    g->s.day = 1;
    g->s.hour = 12;
    g->s.leak_fitted = true;
    g->s.leak = HV_NO;
    hv_init(&g->c, b, NULL, 1);
    sense(g);
}

static void garden_init(garden_t *g, int nzones, int start_pct)
{
    hv_board_cfg_t b = board_cfg(nzones);
    garden_start(g, &b, start_pct);
}

/* Does zone i get water right now? Its pump on, and its valve on if it has one. */
static int watering(const garden_t *g, int i)
{
    const hv_zone_cfg_t *z = &g->c.cfg.zone[i];
    return g->c.out[z->pump_out] && (z->valve_out < 0 || g->c.out[z->valve_out]);
}

static int pumps_on(const garden_t *g)
{
    int n = 0, seen[HV_OUTPUTS_MAX] = {0};
    for (int i = 0; i < g->c.cfg.nzones; i++) {
        int p = g->c.cfg.zone[i].pump_out;
        if (g->c.out[p] && !seen[p]) { seen[p] = 1; n++; }
    }
    return n;
}

/* Run n seconds, one step a second. Unless frozen, sensors follow the soil. */
__attribute__((unused)) static void run_for(garden_t *g, int n, int freeze)
{
    for (int t = 0; t < n; t++) {
        if (!freeze) sense(g);
        hv_step(&g->c, &g->s);
        for (int i = 0; i < g->c.cfg.nzones; i++) {
            if (watering(g, i)) {
                g->water_s[i]++;
                if (g->s.res_low[g->c.cfg.zone[i].reservoir] != HV_NO) g->wrong_water++;
                for (int k = 0; k < g->c.cfg.zone[i].nsensors; k++) {
                    int si = g->c.cfg.zone[i].sensor[k];
                    g->pct[si] += g->pct_per_s[i];
                    if (g->pct[si] > 100) g->pct[si] = 100;
                }
            }
        }
        if (pumps_on(g) > g->max_pumps_at_once) g->max_pumps_at_once = pumps_on(g);
        g->s.now_s++;
    }
}

__attribute__((unused)) static int count_events(const hv_ctrl_t *c, hv_ev_type_t t, int zone)
{
    int n = 0;
    for (int i = 0; i < c->nevents; i++)
        if (c->events[i].type == t && (zone < 0 || c->events[i].zone == zone)) n++;
    return n;
}
