/* Garden controller logic: reservoirs, zones, doses, soaks, locks and every
 * safety stop. Pure C with no I/O, so it builds and is tested on a PC.
 *
 * The model, which covers one pump per plant and a manifold alike:
 *   reservoir  a container of one kind of water (RODI, tap, nutrient mix)
 *              with a low float. A zone can only ever take its own
 *              reservoir's water.
 *   zone       a group of plants watered together, with 1 to 4 soil
 *              sensors; its moisture is the median of its working sensors.
 *   outputs    each zone names the pump channel that feeds it and, on a
 *              shared manifold, its valve channel. A pump channel serves one
 *              zone at a time, and the board never runs more pumps at once
 *              than max_pumps_at_once.
 *
 * The firmware reads the sensors into an hv_snapshot_t, calls hv_step()
 * about once a second and drives each channel from ctrl.out[]. On a start it
 * opens the valve a moment before the pump; on a stop it stops the pump
 * first. Zones, reservoirs and sensors are numbered from 0 here and from 1
 * in the MQTT contract.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "hv_limits.h"

typedef enum { HV_Z_OFF, HV_Z_IDLE, HV_Z_DOSING, HV_Z_SOAKING, HV_Z_LOCKED } hv_zstate_t;
typedef enum { HV_LOCK_NONE, HV_LOCK_NO_RISE, HV_LOCK_LEAK } hv_lock_t;
/* A float or leak sensor: NO, YES, or UNKNOWN (unreadable). UNKNOWN always
 * counts as the unsafe answer. */
typedef enum { HV_NO = 0, HV_YES = 1, HV_UNKNOWN = 2 } hv_tri_t;

typedef enum {
    HV_OK = 0,
    HV_R_UNKNOWN_CMD,
    HV_R_BAD_ARGS,
    HV_R_OVER_LIMIT,
    HV_R_BUSY,
    HV_R_LOCKED,
    HV_R_RESERVOIR_LOW,
    HV_R_LEAK,
    HV_R_STOPPED,
    HV_R_DAILY_CAP,
} hv_reason_t;

/* What kind of sensor it is. The logic treats them all the same way; the
 * type tells the firmware which driver reads it and what units raw is in. */
typedef enum {
    HV_SENS_CAPACITIVE = 0,  /* analog probe through an ADS1115: raw ADC counts */
    HV_SENS_RS485_VWC,       /* Modbus soil probe: volumetric water content x10 */
    HV_SENS_LOAD_CELL,       /* pot or tray weight through an HX711: grams */
    HV_SENS_TENSIOMETER,     /* soil water tension: kPa x10, higher = drier */
} hv_sens_type_t;

/* Each sensor is tuned to its own plant and medium with two readings taken
 * in the pot: cal_dry when the plant needs water, cal_wet just after a full
 * watering. Moisture is then 0 % at the dry point and 100 % at the wet
 * point, so one threshold means the same thing for a Nepenthes in sphagnum
 * and a tomato in soil. Readings past either point just clamp: drier than
 * the dry point is 0 % and still waters.
 *
 * A sensor fault is a reading outside what the sensor can physically give
 * (valid_min to valid_max), such as an unplugged probe at the rail. */
/* Temperature compensation: capacitive probes read a little "wetter" or
 * "drier" as the mix warms. temp_coeff is the raw change per degree C,
 * measured per probe on the bench, and temp_ref_c10 the temperature (x10)
 * the calibration points were taken at. 0 turns it off. */
typedef struct {
    uint8_t type;               /* hv_sens_type_t */
    int32_t cal_dry;
    int32_t cal_wet;
    int32_t valid_min;
    int32_t valid_max;
    int16_t temp_coeff;         /* raw units per degree C */
    int16_t temp_ref_c10;
} hv_sensor_cfg_t;

typedef struct {
    char name[HV_NAME_LEN];     /* "RODI", "Tap", "Nutrients" */
} hv_res_cfg_t;

typedef struct {
    bool     enabled;
    char     name[HV_NAME_LEN];
    uint8_t  reservoir;
    int8_t   pump_out;          /* output channel of the pump feeding this zone */
    int8_t   valve_out;         /* its valve on a shared manifold, -1 for none */
    uint8_t  nsensors;
    uint8_t  sensor[HV_ZONE_SENSORS_MAX];
    uint8_t  water_below_pct;   /* dose when moisture is below this */
    uint16_t dose_s;
    uint32_t soak_s;
    int8_t   hour_from, hour_to; /* allowed hours; equal = all day */
    uint8_t  max_doses_day;
    uint8_t  no_rise_limit;
    uint8_t  min_rise_pct;      /* a dose that doesn't raise moisture this much "didn't rise" */
    uint8_t  disagree_pct;      /* probes further apart than this disagree */
} hv_zone_cfg_t;

typedef struct {
    uint8_t         nzones, nreservoirs, nsensors;
    uint8_t         max_pumps_at_once;
    hv_zone_cfg_t   zone[HV_ZONES_MAX];
    hv_res_cfg_t    res[HV_RESERVOIRS_MAX];
    hv_sensor_cfg_t sensor[HV_SENSORS_MAX];
} hv_board_cfg_t;

#define HV_TEMP_UNKNOWN INT16_MIN

typedef struct {
    bool     ok;                /* false = the read failed */
    int32_t  raw;
    uint32_t age_s;             /* how old the reading is; a node's reading ages until its next report */
    int16_t  temp_c10;          /* mix temperature at the probe x10, or HV_TEMP_UNKNOWN */
} hv_reading_t;

typedef struct {
    uint32_t     now_s;         /* monotonic seconds */
    int32_t      day;           /* local day number; a change resets the daily counts */
    int8_t       hour;          /* local hour 0-23, -1 when the clock isn't set */
    hv_reading_t sensor[HV_SENSORS_MAX];
    hv_tri_t     res_low[HV_RESERVOIRS_MAX];
    bool         leak_fitted;
    hv_tri_t     leak;
    bool         stop_button;
} hv_snapshot_t;

/* What the firmware keeps in flash, so a reboot can't clear a lock or reset
 * the daily caps. */
typedef struct {
    int32_t  day;
    uint8_t  doses_today[HV_ZONES_MAX];
    uint16_t pump_s_today[HV_ZONES_MAX];
    uint8_t  no_rise_count[HV_ZONES_MAX];
    uint8_t  lock[HV_ZONES_MAX];   /* hv_lock_t */
    bool     stopped;
    bool     leak_latched;
} hv_persist_t;

typedef enum {
    HV_EV_DOSE_DONE,     /* zone, a = seconds run, b = 1 if manual, c = 1 if cut short */
    HV_EV_SOAK_RESULT,   /* zone, a = before %, b = after %, c = 1 if it rose */
    HV_EV_LOCK,          /* zone, a = hv_lock_t */
    HV_EV_LOCK_CLEARED,  /* zone */
    HV_EV_STOP,          /* a = HV_STOP_BY_* */
    HV_EV_RESUME,
} hv_ev_type_t;

enum { HV_STOP_BY_COMMAND = 0, HV_STOP_BY_BUTTON = 1, HV_STOP_BY_OUTPUT_FAULT = 2 };

typedef struct {
    hv_ev_type_t type;
    int8_t       zone;
    int32_t      a, b, c;
} hv_event_t;

#define HV_EVENTS_MAX 64

typedef struct {
    hv_zstate_t state;
    uint32_t    started_s;
    uint32_t    until_s;
    uint16_t    planned_s;
    bool        manual;
    int8_t      before_pct;     /* moisture when the dose started, -1 unknown */
    bool        dosed_once;
    uint32_t    last_dose_end_s;
} hv_zone_rt_t;

typedef struct {
    hv_board_cfg_t cfg;
    hv_zone_rt_t   rt[HV_ZONES_MAX];
    hv_persist_t   p;
    bool           out[HV_OUTPUTS_MAX];   /* the only outputs: true = channel on */
    uint8_t        next_zone;             /* where the fair turn starts */
    hv_event_t     events[HV_EVENTS_MAX];
    uint8_t        nevents;
    bool           events_dropped;
} hv_ctrl_t;

/* Clamp a board config to the hard limits and fix what can't work (a zone
 * pointing at a missing reservoir, sensor or channel is switched off).
 * Returns true if anything changed. */
bool hv_cfg_sanitize(hv_board_cfg_t *cfg);

/* Moisture 0-100 from one raw reading, or -1 for a sensor fault or a
 * calibration that can't work. */
int hv_sensor_pct(const hv_sensor_cfg_t *cal, hv_reading_t r);
/* A zone's moisture from its working sensors, or -1 when none work: the
 * median of three or four; with two, their mean when they agree and the
 * wetter one when they don't. */
int hv_zone_pct(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone);
/* How many of a zone's sensors read correctly now. */
int hv_zone_sensors_ok(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone);
/* True when a zone's working probes are further apart than its disagree_pct. */
bool hv_zone_disagree(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone);

/* Every output starts off and nothing resumes. restored may be NULL. */
void hv_init(hv_ctrl_t *c, const hv_board_cfg_t *cfg, const hv_persist_t *restored, int32_t today);

void hv_step(hv_ctrl_t *c, const hv_snapshot_t *s);

/* Commands act at once; publish status after them as after hv_step. */
hv_reason_t hv_cmd_water_now(hv_ctrl_t *c, const hv_snapshot_t *s, int zone, int seconds);
hv_reason_t hv_cmd_clear_lock(hv_ctrl_t *c, const hv_snapshot_t *s, int zone /* -1 = all */);
hv_reason_t hv_cmd_stop(hv_ctrl_t *c, const hv_snapshot_t *s);
hv_reason_t hv_cmd_resume(hv_ctrl_t *c);
/* The board couldn't drive or check its outputs: stop everything, as the
 * stop button does, until resumed. */
void hv_fault_stop(hv_ctrl_t *c, const hv_snapshot_t *s);
hv_reason_t hv_cmd_set(hv_ctrl_t *c, int zone, const char *key, int32_t value);
hv_reason_t hv_cmd_set_name(hv_ctrl_t *c, int zone, const char *name);
hv_reason_t hv_cmd_set_cal(hv_ctrl_t *c, int sensor, int32_t cal_dry, int32_t cal_wet);

/* True when a zone may not pump right now: leak, stop, or its own
 * reservoir low or unreadable. */
bool hv_zone_blocked(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone);
/* The zone a channel is serving now, or -1. */
int hv_out_zone(const hv_ctrl_t *c, int channel);

const char *hv_reason_str(hv_reason_t r);
