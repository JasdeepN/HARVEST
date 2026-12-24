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
