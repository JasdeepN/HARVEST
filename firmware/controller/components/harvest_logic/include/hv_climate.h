/* Grow-area climate: any number of outlets per area, each set as a device
 * with its own thresholds and alarm. Pure C with no I/O, so it builds and is
 * tested on a PC, like the watering logic.
 *
 * An area is one space with one air sensor (a tent or a room), such as a veg
 * area and a flower area. It has a light schedule (its day and night) and
 * its safety limits. An outlet is one switched socket: a smart plug's
 * channel or one of the board's own output channels. Which area an outlet
 * is in is wiring (set at the board), since the area decides which sensor
 * protects it. What it runs (its role), when it switches (its day and night
 * setpoints and band) and when it alarms (its power range, its longest run)
 * are settings, changed from Home Assistant within the hard limits in
 * hv_limits.h. An area can have two heaters with different setpoints (a
 * main and a backup), three fans, a light on its own plug per bar...
 *
 * Roles and what auto does:
 *   light         on in the area's light schedule
 *   heater        on below setpoint - band, off back at the setpoint (temperature)
 *   ac            on above setpoint + band, off back at it (temperature)
 *   humidifier    on below setpoint - band (humidity)
 *   dehumidifier  on above setpoint + band (humidity)
 *   exhaust       on above setpoint + band of its reading (temperature,
 *                 humidity or CO2), and its fresh-air minutes each hour
 *   fan           always, with the lights, or cycling
 *   other         only by hand (mode on or off)
 * Each outlet's mode is auto, on or off; on and off are by hand.
 *
 * The board decides every on and off itself, so the climate keeps running
 * when Ark or the internet is down. What always holds, whatever the
 * settings or modes:
 *   - too hot (the area's max_temp): heaters off; AC, exhaust and fans on
 *   - hotter still (lights_cut): every outlet that isn't cooling (lights,
 *     heaters, humidifiers, other) off until it cools below max_temp and has
 *     stayed off HV_LIGHTS_CUT_HOLD_S, so even a heater set up as a light
 *     can't cook the area
 *   - too humid (max_rh): humidifiers off; dehumidifiers and exhaust on
 *   - no air reading: heaters and humidifiers off; AC and dehumidifiers
 *     off unless set on by hand; exhaust and fans on; lights keep their
 *     schedule
 *   - in one area, no heater starts while an AC is on and no humidifier
 *     while a dehumidifier is (cooling and drying win when both are wanted)
 *   - a leak or the stop button: heaters and humidifiers off
 *   - compressors (AC, dehumidifier) and heaters keep a minimum off and on
 *     time; a safety reason still turns a device off at once
 *   - the clock not set: lights off, unless the area's lights run around
 *     the clock
 *
 * Areas and outlets count from 0 here and from 1 in the MQTT contract. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_ctrl.h"

typedef enum {
    HV_ROLE_LIGHT = 0,
    HV_ROLE_HEATER,
    HV_ROLE_AC,
    HV_ROLE_HUMIDIFIER,
    HV_ROLE_DEHUMIDIFIER,
    HV_ROLE_EXHAUST,
    HV_ROLE_FAN,
    HV_ROLE_OTHER,
    HV_ROLES
} hv_role_t;

typedef enum { HV_MODE_AUTO = 0, HV_MODE_ON, HV_MODE_OFF, HV_MODES } hv_mode_t;
typedef enum { HV_READ_TEMP = 0, HV_READ_RH, HV_READ_CO2, HV_READS } hv_reading_kind_t;
typedef enum { HV_FAN_ALWAYS = 0, HV_FAN_WITH_LIGHTS, HV_FAN_CYCLE, HV_FAN_MODES } hv_fan_mode_t;

/* A label for the area's stage of growth; area_preset loads starting values
 * for it into the area and its outlets. */
typedef enum { HV_PHASE_VEG = 0, HV_PHASE_FLOWER, HV_PHASE_CLONE, HV_PHASE_DRY, HV_PHASE_OTHER, HV_PHASES } hv_phase_t;

/* Why an outlet is in the state it is, for the status and Home Assistant. */
typedef enum {
    HV_WHY_AREA_OFF = 0,
    HV_WHY_TARGET,          /* following its setpoint */
    HV_WHY_SCHEDULE,        /* the light schedule, or a fan's mode */
    HV_WHY_FRESH_AIR,
    HV_WHY_HAND,            /* mode on or off */
    HV_WHY_TOO_HOT,
    HV_WHY_TOO_HUMID,
    HV_WHY_NO_AIR,
    HV_WHY_NO_CLOCK,
    HV_WHY_STOPPED,
    HV_WHY_LEAK,
    HV_WHY_INTERLOCK,       /* its opposite is on in the area */
    HV_WHY_MIN_TIME,
    HV_WHYS
} hv_why_t;

/* An outlet's alarms, as bits. */
enum {
    HV_ALARM_NO_POWER = 1 << 0,    /* on, but drawing less than watts_min */
    HV_ALARM_OVER_POWER = 1 << 1,  /* drawing more than watts_max */
    HV_ALARM_ON_TOO_LONG = 1 << 2, /* on longer than max_on_min without a break */
};

typedef struct {
    bool     enabled;
    char     name[HV_NAME_LEN];
    uint8_t  phase;              /* hv_phase_t */
    uint16_t light_on_min;       /* minute of the day the lights come on, 0-1439 */
    uint16_t light_min;          /* minutes on per day: 0 = never, 1440 = always */
    int16_t  max_temp_c10;       /* too hot */
    int16_t  lights_cut_c10;     /* everything but cooling off at or above this */
    uint8_t  max_rh;             /* too humid */
} hv_area_cfg_t;

typedef struct {
    char     name[HV_NAME_LEN];
    uint8_t  area;               /* wiring */
    uint8_t  role;               /* hv_role_t */
    uint8_t  mode;               /* hv_mode_t */
    uint8_t  reading;            /* hv_reading_kind_t; fixed by role except for exhaust */
    int32_t  day_set;            /* tenths of the reading's unit: 0.1 C, 0.1 %, 0.1 ppm */
    int32_t  night_set;
    int32_t  band;
    uint8_t  fan_mode;           /* fans */
    uint8_t  fan_on_min, fan_off_min;
    uint8_t  fresh_air_min;      /* exhaust: minutes at the start of each hour */
    uint16_t watts_min;          /* alarms, 0 = off */
    uint16_t watts_max;
    uint16_t max_on_min;
} hv_outlet_cfg_t;

typedef struct {
    uint8_t         nareas, noutlets;
    hv_area_cfg_t   area[HV_AREAS_MAX];
    hv_outlet_cfg_t outlet[HV_OUTLETS_MAX];
} hv_climate_cfg_t;

typedef struct {
    bool     ok;                 /* false: no good read since boot */
    int16_t  temp_c10;           /* the last good read */
    int16_t  rh_x10;             /* humidity, tenths of a % */
    int32_t  co2_x10;            /* tenths of a ppm; -1 when the area has no CO2 sensor */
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
} hv_outlet_rt_t;

typedef struct {
    bool     day;                /* the light schedule says on */
    bool     heat_cut;           /* everything but cooling held off for heat */
    uint32_t heat_cut_s;
    bool     air_ok;
} hv_area_rt_t;

typedef struct {
    hv_climate_cfg_t cfg;
    hv_area_rt_t     area_rt[HV_AREAS_MAX];
    hv_outlet_rt_t   rt[HV_OUTLETS_MAX];
} hv_climate_t;

/* A new area: off, with the veg light schedule and limits. */
hv_area_cfg_t hv_area_new(void);
/* An outlet with a role's starting values for a phase: a place to begin
 * tuning, not advice for any one plant. Keeps its name, area and mode. */
void hv_outlet_set_role(hv_outlet_cfg_t *o, uint8_t role, uint8_t phase);
/* Starting values for a phase into an area and every outlet in it. */
void hv_area_preset(hv_climate_cfg_t *cfg, int area, uint8_t phase);
/* Clamp every setting to the hard limits. An area whose limits contradict
 * each other is switched off; an outlet whose setpoints would sit past its
 * area's too-hot or too-humid limit goes to mode off. Returns true if
 * anything changed. */
bool hv_climate_sanitize(hv_climate_cfg_t *cfg);

/* Everything starts off. Compressors and heaters wait out their minimum off
 * time from now, since the power may have just come back. */
void hv_climate_init(hv_climate_t *c, const hv_climate_cfg_t *cfg, uint32_t now_s);
void hv_climate_step(hv_climate_t *c, const hv_clim_snap_t *s);
static inline bool hv_outlet_want(const hv_climate_t *c, int outlet) { return c->rt[outlet].on; }

/* An outlet's alarms now (HV_ALARM_* bits). watts: its plug's measurement,
 * NAN when it has none. */
uint8_t hv_outlet_alarms(const hv_climate_t *c, int outlet, float watts, uint32_t now_s);

/* From Home Assistant. Area keys: on, phase, light_on_min, light_min,
 * max_temp_c10, lights_cut_c10, max_rh. Outlet keys: role, mode, reading,
 * day_set, night_set, band, fan_mode, fan_on_min, fan_off_min,
 * fresh_air_min, watts_min, watts_max, max_on_min. An unknown key is
 * bad_args (and on with anything but 0 or 1); a value past the hard limits,
 * or one that contradicts the area's limits, is over_limit and changes
 * nothing. A role change loads that role's starting values. */
hv_reason_t hv_area_set(hv_climate_t *c, int area, const char *key, int32_t value);
hv_reason_t hv_outlet_set(hv_climate_t *c, int outlet, const char *key, int32_t value);
hv_reason_t hv_area_set_name(hv_climate_t *c, int area, const char *name);
hv_reason_t hv_outlet_set_name(hv_climate_t *c, int outlet, const char *name);
hv_reason_t hv_area_load_preset(hv_climate_t *c, int area, int32_t phase);

const char *hv_role_name(int role);       /* "light", "heater", ... */
const char *hv_why_name(int why);
const char *hv_phase_name(int phase);
const char *hv_mode_name(int mode);
const char *hv_reading_name(int reading); /* "temp", "rh", "co2" */
