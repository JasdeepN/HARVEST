/* Hard limits for one garden controller board.
 *
 * Compile-time constants, so no setting, command or bad config in flash can
 * go past them. Settings are clamped to them on load and refused past them
 * on change. More plants than one board holds means more boards, each with
 * its own name on MQTT.
 *
 * TO SET WITH JAS once the pumps are known (rated current, flow per second):
 *   HV_DOSE_S_MAX, HV_PUMP_S_DAY_MAX, HV_PUMPS_AT_ONCE_MAX. The values here
 *   are cautious placeholders, not measurements.
 */
#pragma once

#define HV_ZONES_MAX          16    /* plant groups per board */
#define HV_RESERVOIRS_MAX     4     /* e.g. RODI, tap, nutrient mix */
#define HV_SENSORS_MAX        32    /* wired probes and battery sensor nodes together */
#define HV_ZONE_SENSORS_MAX   4     /* sensors one zone can average */
#define HV_OUTPUTS_MAX        32    /* pump and valve channels (GPIO or I2C expanders) */
#define HV_PUMPS_AT_ONCE_MAX  4     /* what one supply may carry (placeholder) */

#define HV_DOSE_S_MIN         1
#define HV_DOSE_S_MAX         120   /* one dose, auto or manual (placeholder) */
#define HV_PUMP_S_DAY_MAX     1800  /* all doses of one zone in one day (placeholder) */
#define HV_DOSES_DAY_MAX      24    /* doses of one zone in one day */

#define HV_SOAK_S_MIN         300   /* water needs time to reach the sensor */
#define HV_SOAK_S_MAX         21600

#define HV_NO_RISE_LIMIT_MAX  10    /* doses in a row with no rise before a lock */
#define HV_MIN_RISE_PCT_MAX   50

/* Calibration: the dry and wet points must be at least this far apart in
 * the sensor's own units, or readings can't be turned into percent. */
#define HV_CAL_SPAN_MIN       10

/* A reading older than this counts as missing, so a sensor node that goes
 * quiet (flat battery, out of range) stops its zones watering, never leaves
 * them watering on an old dry reading. Nodes report every 5 minutes. */
#define HV_READING_MAX_AGE_S  900

/* Two probes in one zone further apart than this (in percent) disagree: the
 * zone goes by the wetter one and reports it, since a probe pulled out of
 * the mix reads dry and must not flood the pot. */
#define HV_DISAGREE_PCT_MIN   5
#define HV_DISAGREE_PCT_MAX   100

#define HV_NAME_LEN           24

/* Grow-area climate (hv_climate.h). Settings from Home Assistant are clamped
 * to these on load and refused past them on change. */
#define HV_AREAS_MAX          4     /* grow areas per board, each with its own air sensor */
#define HV_OUTLETS_MAX        32    /* switched outlets (plug channels or board channels) */
/* Outlet setpoints, in tenths of their reading's unit */
#define HV_SET_TEMP_MIN       100   /* 10.0 to 32.0 C */
#define HV_SET_TEMP_MAX       320
#define HV_BAND_TEMP_MIN      3     /* 0.3 to 5.0 C */
#define HV_BAND_TEMP_MAX      50
#define HV_SET_RH_MIN         200   /* 20 to 90 % */
#define HV_SET_RH_MAX         950   /* 95 %: highland Nepenthes at night */
#define HV_BAND_RH_MIN        20    /* 2 to 20 % */
#define HV_BAND_RH_MAX        200
#define HV_SET_CO2_MIN        4000  /* 400 to 5000 ppm */
#define HV_SET_CO2_MAX        50000
#define HV_BAND_CO2_MIN       500   /* 50 to 1000 ppm */
#define HV_BAND_CO2_MAX       10000
#define HV_WATTS_MAX          4000  /* alarm range */
#define HV_ON_ALARM_MAX_MIN   10080 /* a week */
#define HV_MAX_TEMP_MIN_C10   200   /* an area's too-hot limit: 20.0 to 38.0 C */
#define HV_MAX_TEMP_MAX_C10   380
#define HV_LIGHTS_CUT_MAX_C10 400   /* everything but cooling off by 40.0 C whatever the settings */
#define HV_MAX_RH_MIN         40
#define HV_MAX_RH_MAX         95
/* An air reading older than this counts as missing. Air is read every 5 s,
 * so this rides out a few failed reads without flipping devices. */
#define HV_AIR_MAX_AGE_S      30
/* Outlets cut for heat stay off at least this long before they may return. */
#define HV_LIGHTS_CUT_HOLD_S  600
/* Minimum times, so a compressor or a heater never cycles fast. */
#define HV_COMPRESSOR_MIN_OFF_S 180
#define HV_COMPRESSOR_MIN_ON_S  180
#define HV_HEATER_MIN_S         60
#define HV_WATER_DEV_MIN_S      30  /* humidifier */
#define HV_EXHAUST_MIN_S        30
/* An outlet on but drawing under its watts_min only alarms after this long
 * (a heater's thermostat or a compressor's start delay). */
#define HV_RULES_MAX          32    /* rules per board */
#define HV_RULE_CONDS         3     /* conditions per rule, all must hold */
#define HV_RULE_HOLD_MAX_S    3600
#define HV_VPD_MIN_X100       30    /* 0.30 kPa */
#define HV_VPD_MAX_X100       250   /* 2.50 kPa */
#define HV_LEAF_OFFSET_MAX_C10 50
#define HV_SETTLE_RATE_MAX    50    /* tenths per minute */
#define HV_SETTLE_MAX_S       1800
#define HV_RATE_WINDOW_MIN    5     /* rates are over the last 5 minutes (at least 2) */
#define HV_NO_POWER_GRACE_S     120
