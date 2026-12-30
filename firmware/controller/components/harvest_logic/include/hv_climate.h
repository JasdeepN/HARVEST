/* Grow-area climate: lights, heater, AC, humidifier, dehumidifier, exhaust
 * and circulation fans, each grow area with its own settings. Pure C with
 * no I/O, so it builds and is tested on a PC, like the watering logic.
 *
 * An area is one space with one air sensor (a tent or a room), such as a veg
 * area and a flower area that need very different conditions. Each area has
 * its own light schedule, day and night temperature and humidity targets,
 * and limits; all of them can be changed from Home Assistant, and none past
 * the hard limits in hv_limits.h.
 *
 * The board decides every on and off itself, so the climate keeps running
 * when Ark or the internet is down. The firmware fills an hv_clim_snap_t,
 * calls hv_climate_step() about once a second and switches each device
 * (a smart plug or one of the board's own output channels) from want[].
 *
 * What always holds, whatever the settings:
 *   - too hot (at or above max_temp): heater off; AC, exhaust and fans on
 *   - hotter still (at or above lights_cut): lights off until it cools below
 *     max_temp and has stayed off at least HV_LIGHTS_CUT_HOLD_S
 *   - too humid (at or above max_rh): humidifier off; dehumidifier and
 *     exhaust on
 *   - no air reading: heater, humidifier, AC and dehumidifier off; exhaust
 *     and fans on; lights keep their schedule
 *   - the heater and the AC never run together, nor the humidifier and the
 *     dehumidifier
 *   - a leak or the stop button: heater and humidifier off
 *   - compressors (AC, dehumidifier) and the heater keep a minimum off time
 *     and on time, so they never cycle fast; a safety reason still turns a
 *     device off at once
 *   - the clock not set: lights off (a broken night in flower is worse than
 *     a late morning), unless the area's lights run around the clock
 *
 * Areas count from 0 here and from 1 in the MQTT contract. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_ctrl.h"

typedef enum {
    HV_DEV_LIGHT = 0,
    HV_DEV_HEATER,
    HV_DEV_AC,
    HV_DEV_HUMIDIFIER,
    HV_DEV_DEHUMIDIFIER,
    HV_DEV_EXHAUST,
    HV_DEV_FAN,
    HV_DEVS
} hv_dev_t;

/* A label for the area's stage of growth. It doesn't change what the logic
 * does by itself; area_preset loads starting values for it. */
typedef enum { HV_PHASE_VEG = 0, HV_PHASE_FLOWER, HV_PHASE_CLONE, HV_PHASE_DRY, HV_PHASE_OTHER, HV_PHASES } hv_phase_t;

/* Why a device is in the state it is, for the status and for Home Assistant. */
typedef enum {
    HV_WHY_NOT_FITTED = 0,  /* the area has no such device */
    HV_WHY_AREA_OFF,        /* the area is switched off */
    HV_WHY_TARGET,          /* following the temperature or humidity target */
    HV_WHY_SCHEDULE,        /* lights' schedule, or a fan's mode */
    HV_WHY_FRESH_AIR,       /* exhaust's fresh-air minutes */
    HV_WHY_TOO_HOT,
    HV_WHY_TOO_HUMID,
    HV_WHY_NO_AIR,          /* no air reading */
    HV_WHY_NO_CLOCK,
    HV_WHY_STOPPED,
    HV_WHY_LEAK,
    HV_WHY_INTERLOCK,       /* its opposite is running */
    HV_WHY_MIN_TIME,        /* waiting out its minimum on or off time */
    HV_WHYS
} hv_why_t;

typedef enum { HV_FAN_ALWAYS = 0, HV_FAN_WITH_LIGHTS, HV_FAN_CYCLE, HV_FAN_MODES } hv_fan_mode_t;

typedef struct {
    bool     enabled;
    char     name[HV_NAME_LEN];
    uint8_t  phase;              /* hv_phase_t */
    uint8_t  fitted;             /* bit per hv_dev_t: what the area has (from the wiring) */
    uint16_t light_on_min;       /* minute of the day the lights come on, 0-1439 */
    uint16_t light_min;          /* minutes on per day: 0 = never, 1440 = always */
    int16_t  day_temp_c10;       /* targets, tenths of a degree C; "day" = lights' on time */
    int16_t  night_temp_c10;
    int16_t  temp_band_c10;      /* heat below target - band, cool above target + band */
    uint8_t  day_rh;             /* humidity targets, % */
    uint8_t  night_rh;
    uint8_t  rh_band;
    int16_t  max_temp_c10;       /* too hot: heater off, AC, exhaust and fans on */
    int16_t  lights_cut_c10;     /* lights off at or above this */
    uint8_t  max_rh;             /* too humid: humidifier off, dehumidifier and exhaust on */
    uint8_t  fan_mode;           /* hv_fan_mode_t */
    uint8_t  fan_on_min;         /* HV_FAN_CYCLE: minutes on, then minutes off */
    uint8_t  fan_off_min;
    uint8_t  exhaust_min_hour;   /* fresh air: exhaust minutes at the start of each hour */
} hv_area_cfg_t;

typedef struct {
    uint8_t       nareas;
    hv_area_cfg_t area[HV_AREAS_MAX];
} hv_climate_cfg_t;

typedef struct {
    bool     ok;                 /* false: no good read since boot */
    int16_t  temp_c10;           /* the last good read */
    int16_t  rh_x10;             /* humidity, tenths of a % */
    uint32_t age_s;              /* since the last good read; past HV_AIR_MAX_AGE_S it isn't used */
} hv_air_reading_t;

typedef struct {
    uint32_t         now_s;      /* monotonic seconds */
    int16_t          minute;     /* local minute of the day 0-1439, -1 when the clock isn't set */
    hv_air_reading_t air[HV_AREAS_MAX];
    bool             stopped;    /* the watering stop (button or command) */
    bool             leak;       /* a leak now or latched */
} hv_clim_snap_t;

typedef struct {
    bool     on;
    uint8_t  why;                /* hv_why_t */
    uint32_t since_s;            /* when it last changed */
} hv_dev_rt_t;

typedef struct {
    hv_dev_rt_t dev[HV_DEVS];
    bool        day;             /* the light schedule says on */
    bool        heat_cut;        /* lights held off for heat */
    uint32_t    heat_cut_s;
    bool        air_ok;
    int16_t     target_temp_c10;
    uint8_t     target_rh;
} hv_area_rt_t;

typedef struct {
    hv_climate_cfg_t cfg;
    hv_area_rt_t     rt[HV_AREAS_MAX];
} hv_climate_t;

/* Starting values for a phase: a place to begin tuning, not advice for any
 * one plant. Keeps the name and fitted devices; the area stays as switched
 * on or off as it was. */
void hv_area_preset(hv_area_cfg_t *a, uint8_t phase);
/* A new area: off, with the veg starting values. */
hv_area_cfg_t hv_area_new(void);
/* Clamp every setting to the hard limits; an area whose settings contradict
 * each other (a target above its own too-hot limit) is switched off.
 * Returns true if anything changed. */
bool hv_climate_sanitize(hv_climate_cfg_t *cfg);

/* Everything starts off. Compressors and the heater wait out their minimum
 * off time from now, since the power may have just come back. */
void hv_climate_init(hv_climate_t *c, const hv_climate_cfg_t *cfg, uint32_t now_s);
void hv_climate_step(hv_climate_t *c, const hv_clim_snap_t *s);
static inline bool hv_climate_want(const hv_climate_t *c, int area, int dev) { return c->rt[area].dev[dev].on; }

/* Change one setting from Home Assistant. Keys: on, phase, light_on_min,
 * light_min, day_temp_c10, night_temp_c10, temp_band_c10, day_rh, night_rh,
 * rh_band, max_temp_c10, lights_cut_c10, max_rh, fan_mode, fan_on_min,
 * fan_off_min, exhaust_min_hour. An unknown key is bad_args; a value past
 * the hard limits, or one that would contradict the area's other settings,
 * is over_limit and changes nothing. */
hv_reason_t hv_area_set(hv_climate_t *c, int area, const char *key, int32_t value);
hv_reason_t hv_area_set_name(hv_climate_t *c, int area, const char *name);
hv_reason_t hv_area_load_preset(hv_climate_t *c, int area, int32_t phase);

const char *hv_dev_name(int dev);       /* "light", "heater", ... */
int hv_dev_from_name(const char *name); /* -1 if unknown */
const char *hv_why_name(int why);
const char *hv_phase_name(int phase);
