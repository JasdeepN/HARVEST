#include "hv_climate.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const ROLE_NAMES[HV_ROLES] = {"light", "heater", "ac", "humidifier", "dehumidifier",
                                                 "exhaust", "fan", "other"};
static const char *const WHY_NAMES[HV_WHYS] = {"area_off", "target", "schedule", "fresh_air", "hand",
                                               "too_hot",  "too_humid", "no_air", "no_clock", "stopped",
                                               "leak",     "interlock", "min_time", "rule", "settling"};
static const char *const PHASE_NAMES[HV_PHASES] = {"veg", "flower", "clone", "dry", "other"};
static const char *const MODE_NAMES[HV_MODES] = {"auto", "on", "off"};
static const char *const READ_NAMES[HV_READS] = {"temp", "rh", "co2"};
static const char *const SRC_NAMES[HV_SRCS] = {"temp", "rh", "co2", "vpd", "temp_rate", "rh_rate",
                                               "day", "outlet_on", "watts", "moisture"};
static const char *const OP_NAMES[HV_OPS] = {"above", "below", "is"};

const char *hv_role_name(int r) { return r >= 0 && r < HV_ROLES ? ROLE_NAMES[r] : "other"; }
const char *hv_why_name(int w) { return w >= 0 && w < HV_WHYS ? WHY_NAMES[w] : "area_off"; }
const char *hv_phase_name(int p) { return p >= 0 && p < HV_PHASES ? PHASE_NAMES[p] : "other"; }
const char *hv_mode_name(int m) { return m >= 0 && m < HV_MODES ? MODE_NAMES[m] : "off"; }
const char *hv_reading_name(int r) { return r >= 0 && r < HV_READS ? READ_NAMES[r] : "temp"; }
const char *hv_src_name(int r) { return r >= 0 && r < HV_SRCS ? SRC_NAMES[r] : "temp"; }
const char *hv_op_name(int r) { return r >= 0 && r < HV_OPS ? OP_NAMES[r] : "above"; }

/* ---- starting values ---- */

/* Per phase: area light times and limits, then day/night setpoints by role. */
typedef struct {
    uint16_t on_min, light_min;
    int16_t  max_temp, lights_cut;
    uint8_t  max_rh;
    int32_t  heater[2], ac[2], humid[2], dehumid[2], exhaust[2];
    int32_t  rh_band;
    uint8_t  fresh_air;
    uint16_t vpd[2];             /* day, night, kPa x 100 */
} preset_t;

static const preset_t PRESETS[HV_PHASES] = {
    /* veg */    {360, 1080, 300, 330, 80, {250, 210}, {280, 240}, {650, 600}, {700, 650}, {280, 240}, 50, 10, {100, 80}},
    /* flower */ {480, 720, 290, 320, 65, {240, 200}, {270, 230}, {500, 450}, {550, 500}, {270, 230}, 50, 15, {120, 100}},
    /* clone */  {360, 1080, 290, 320, 90, {240, 220}, {280, 260}, {750, 750}, {850, 850}, {280, 260}, 50, 5, {60, 50}},
    /* dry */    {0, 0, 240, 260, 70, {180, 180}, {200, 200}, {600, 600}, {650, 650}, {220, 220}, 30, 5, {90, 90}},
    /* other */  {360, 1080, 300, 330, 80, {250, 210}, {280, 240}, {650, 600}, {700, 650}, {280, 240}, 50, 10, {100, 80}},
};

hv_area_cfg_t hv_area_new(void)
{
    hv_area_cfg_t a;
    memset(&a, 0, sizeof a);
    const preset_t *p = &PRESETS[HV_PHASE_VEG];
    a.phase = HV_PHASE_VEG;
    a.light_on_min = p->on_min;
    a.light_min = p->light_min;
    a.max_temp_c10 = p->max_temp;
    a.lights_cut_c10 = p->lights_cut;
    a.max_rh = p->max_rh;
    a.vpd_day_x100 = p->vpd[0];
    a.vpd_night_x100 = p->vpd[1];
    a.leaf_offset_c10 = 20;
    a.settle_s = 300;            /* settle_temp and settle_rh 0: settle off */
    return a;
}

static uint8_t role_reading(uint8_t role, uint8_t current)
{
    switch (role) {
    case HV_ROLE_HUMIDIFIER:
    case HV_ROLE_DEHUMIDIFIER: return HV_READ_RH;
    case HV_ROLE_EXHAUST: return current < HV_READS ? current : HV_READ_TEMP;
    default: return HV_READ_TEMP;
    }
}

static void exhaust_defaults(hv_outlet_cfg_t *o, const preset_t *p)
{
    if (o->reading == HV_READ_RH) {
        o->day_set = p->dehumid[0] + 50;
        o->night_set = p->dehumid[1] + 50;
        o->band = p->rh_band;
    } else if (o->reading == HV_READ_CO2) {
        o->day_set = o->night_set = 12000;
        o->band = 1000;
    } else {
        o->day_set = p->exhaust[0];
        o->night_set = p->exhaust[1];
        o->band = 10;
    }
}

void hv_outlet_set_role(hv_outlet_cfg_t *o, uint8_t role, uint8_t phase)
{
    if (role >= HV_ROLES) role = HV_ROLE_OTHER;
    if (phase >= HV_PHASES) phase = HV_PHASE_OTHER;
    const preset_t *p = &PRESETS[phase];
    uint8_t keep_reading = role == HV_ROLE_EXHAUST && o->role == HV_ROLE_EXHAUST ? o->reading : HV_READ_TEMP;
    o->role = role;
    o->reading = role_reading(role, keep_reading);
    o->band = role == HV_ROLE_HUMIDIFIER || role == HV_ROLE_DEHUMIDIFIER ? p->rh_band : 10;
    o->fan_mode = HV_FAN_ALWAYS;
    o->fan_on_min = 15;
    o->fan_off_min = 15;
    o->fresh_air_min = 0;
    switch (role) {
    case HV_ROLE_HEATER: o->day_set = p->heater[0]; o->night_set = p->heater[1]; break;
    case HV_ROLE_AC: o->day_set = p->ac[0]; o->night_set = p->ac[1]; break;
    case HV_ROLE_HUMIDIFIER: o->day_set = p->humid[0]; o->night_set = p->humid[1]; break;
    case HV_ROLE_DEHUMIDIFIER: o->day_set = p->dehumid[0]; o->night_set = p->dehumid[1]; break;
    case HV_ROLE_EXHAUST: exhaust_defaults(o, p); o->fresh_air_min = p->fresh_air; break;
    default: o->day_set = o->night_set = 250; break;   /* unused by lights, fans and other */
    }
}

void hv_area_preset(hv_climate_cfg_t *cfg, int area, uint8_t phase)
{
    if (phase >= HV_PHASES) phase = HV_PHASE_OTHER;
    const preset_t *p = &PRESETS[phase];
    hv_area_cfg_t *a = &cfg->area[area];
    a->phase = phase;
    a->light_on_min = p->on_min;
    a->light_min = p->light_min;
    a->max_temp_c10 = p->max_temp;
    a->lights_cut_c10 = p->lights_cut;
    a->max_rh = p->max_rh;
    a->vpd_day_x100 = p->vpd[0];   /* VPD mode itself, the leaf offset and settle stay */
    a->vpd_night_x100 = p->vpd[1];
    for (int i = 0; i < cfg->noutlets; i++) {
        hv_outlet_cfg_t *o = &cfg->outlet[i];
        if (o->area != area) continue;
        uint8_t mode = o->mode, fan = o->fan_mode, on = o->fan_on_min, off = o->fan_off_min;
        hv_outlet_set_role(o, o->role, phase);
        o->mode = mode;            /* a hand setting stays, and so does a fan's pattern */
        o->fan_mode = fan;
        o->fan_on_min = on;
        o->fan_off_min = off;
    }
}

/* ---- limits ---- */

static bool in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; }

static void set_limits(uint8_t reading, int32_t *lo, int32_t *hi, int32_t *blo, int32_t *bhi)
{
    switch (reading) {
    case HV_READ_RH: *lo = HV_SET_RH_MIN; *hi = HV_SET_RH_MAX; *blo = HV_BAND_RH_MIN; *bhi = HV_BAND_RH_MAX; break;
    case HV_READ_CO2: *lo = HV_SET_CO2_MIN; *hi = HV_SET_CO2_MAX; *blo = HV_BAND_CO2_MIN; *bhi = HV_BAND_CO2_MAX; break;
    default: *lo = HV_SET_TEMP_MIN; *hi = HV_SET_TEMP_MAX; *blo = HV_BAND_TEMP_MIN; *bhi = HV_BAND_TEMP_MAX; break;
    }
}

static bool area_ok(const hv_area_cfg_t *a)
{
    return a->phase < HV_PHASES && a->light_on_min < 1440 && a->light_min <= 1440 &&
           in_range(a->max_temp_c10, HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10) &&
           in_range(a->lights_cut_c10, HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10) &&
           a->lights_cut_c10 >= a->max_temp_c10 && in_range(a->max_rh, HV_MAX_RH_MIN, HV_MAX_RH_MAX) &&
           in_range(a->vpd_day_x100, HV_VPD_MIN_X100, HV_VPD_MAX_X100) &&
           in_range(a->vpd_night_x100, HV_VPD_MIN_X100, HV_VPD_MAX_X100) &&
           a->leaf_offset_c10 <= HV_LEAF_OFFSET_MAX_C10 && a->settle_temp_c10 <= HV_SETTLE_RATE_MAX &&
           a->settle_rh_x10 <= HV_SETTLE_RATE_MAX && a->settle_s <= HV_SETTLE_MAX_S;
}

/* The outlet on its own, against the hard limits. */
static bool outlet_ok(const hv_outlet_cfg_t *o)
{
    int32_t lo, hi, blo, bhi;
    set_limits(o->reading, &lo, &hi, &blo, &bhi);
    return o->role < HV_ROLES && o->mode < HV_MODES && o->reading == role_reading(o->role, o->reading) &&
           in_range(o->day_set, lo, hi) && in_range(o->night_set, lo, hi) && in_range(o->band, blo, bhi) &&
           o->fan_mode < HV_FAN_MODES && in_range(o->fan_on_min, 1, 60) && o->fan_off_min <= 60 &&
           o->fresh_air_min <= 60 && o->watts_min <= HV_WATTS_MAX && o->watts_max <= HV_WATTS_MAX &&
           (o->watts_max == 0 || o->watts_min <= o->watts_max) && o->max_on_min <= HV_ON_ALARM_MAX_MIN;
}

/* The outlet against its area: no heater set to heat into the area's
 * too-hot limit, no humidifier into its too-humid one. */
static bool outlet_fits(const hv_outlet_cfg_t *o, const hv_area_cfg_t *a)
{
    if (o->role == HV_ROLE_HEATER) return o->day_set < a->max_temp_c10 && o->night_set < a->max_temp_c10;
    if (o->role == HV_ROLE_HUMIDIFIER) return o->day_set < a->max_rh * 10 && o->night_set < a->max_rh * 10;
    return true;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

bool hv_climate_sanitize(hv_climate_cfg_t *cfg)
{
    hv_climate_cfg_t before = *cfg;
    if (cfg->nareas > HV_AREAS_MAX) cfg->nareas = HV_AREAS_MAX;
    if (cfg->noutlets > HV_OUTLETS_MAX) cfg->noutlets = HV_OUTLETS_MAX;
    for (int i = 0; i < cfg->nareas; i++) {
        hv_area_cfg_t *a = &cfg->area[i];
        a->name[HV_NAME_LEN - 1] = '\0';
        if (a->phase >= HV_PHASES) a->phase = HV_PHASE_OTHER;
        if (a->light_on_min >= 1440) a->light_on_min = 0;
        if (a->light_min > 1440) a->light_min = 1440;
        a->max_temp_c10 = (int16_t)clampi(a->max_temp_c10, HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10);
        a->lights_cut_c10 = (int16_t)clampi(a->lights_cut_c10, HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10);
        a->max_rh = (uint8_t)clampi(a->max_rh, HV_MAX_RH_MIN, HV_MAX_RH_MAX);
        a->vpd_day_x100 = (uint16_t)clampi(a->vpd_day_x100, HV_VPD_MIN_X100, HV_VPD_MAX_X100);
        a->vpd_night_x100 = (uint16_t)clampi(a->vpd_night_x100, HV_VPD_MIN_X100, HV_VPD_MAX_X100);
        a->leaf_offset_c10 = (uint8_t)clampi(a->leaf_offset_c10, 0, HV_LEAF_OFFSET_MAX_C10);
        a->settle_temp_c10 = (uint8_t)clampi(a->settle_temp_c10, 0, HV_SETTLE_RATE_MAX);
        a->settle_rh_x10 = (uint8_t)clampi(a->settle_rh_x10, 0, HV_SETTLE_RATE_MAX);
        a->settle_s = (uint16_t)clampi(a->settle_s, 0, HV_SETTLE_MAX_S);
        if (!area_ok(a)) a->enabled = false;
    }
    for (int i = 0; i < cfg->noutlets; i++) {
        hv_outlet_cfg_t *o = &cfg->outlet[i];
        o->name[HV_NAME_LEN - 1] = '\0';
        if (o->area >= cfg->nareas) {     /* no area: nothing protects it, so it never runs */
            o->area = 0;
            o->mode = HV_MODE_OFF;
        }
        uint8_t phase = cfg->nareas ? cfg->area[o->area].phase : HV_PHASE_VEG;
        if (o->role >= HV_ROLES || o->reading != role_reading(o->role, o->reading)) {
            uint8_t mode = o->mode;
            hv_outlet_set_role(o, o->role >= HV_ROLES ? HV_ROLE_OTHER : o->role, phase);
            o->mode = mode;
        }
        int32_t lo, hi, blo, bhi;
        set_limits(o->reading, &lo, &hi, &blo, &bhi);
        o->day_set = clampi(o->day_set, lo, hi);
        o->night_set = clampi(o->night_set, lo, hi);
        o->band = clampi(o->band, blo, bhi);
        if (o->mode >= HV_MODES) o->mode = HV_MODE_OFF;
        if (o->fan_mode >= HV_FAN_MODES) o->fan_mode = HV_FAN_ALWAYS;
        o->fan_on_min = (uint8_t)clampi(o->fan_on_min, 1, 60);
        o->fan_off_min = (uint8_t)clampi(o->fan_off_min, 0, 60);
        o->fresh_air_min = (uint8_t)clampi(o->fresh_air_min, 0, 60);
        o->watts_min = (uint16_t)clampi(o->watts_min, 0, HV_WATTS_MAX);
        o->watts_max = (uint16_t)clampi(o->watts_max, 0, HV_WATTS_MAX);
        if (o->watts_max && o->watts_min > o->watts_max) o->watts_min = 0;
        o->max_on_min = (uint16_t)clampi(o->max_on_min, 0, HV_ON_ALARM_MAX_MIN);
        if (cfg->nareas && !outlet_fits(o, &cfg->area[o->area])) o->mode = HV_MODE_OFF;
    }
    if (cfg->nrules > HV_RULES_MAX) cfg->nrules = HV_RULES_MAX;
    for (int i = 0; i < cfg->nrules; i++) {
        if (!hv_rule_ok(cfg, &cfg->rule[i])) cfg->rule[i].on = false;   /* kept for Home Assistant to fix */
    }
    return memcmp(&before, cfg, sizeof before) != 0;
}

/* ---- changes from Home Assistant ---- */

typedef struct { const char *key; int32_t lo, hi; } key_t_;

static const key_t_ AREA_KEYS[] = {
    {"on", 0, 1}, {"phase", 0, HV_PHASES - 1}, {"light_on_min", 0, 1439}, {"light_min", 0, 1440},
    {"max_temp_c10", HV_MAX_TEMP_MIN_C10, HV_MAX_TEMP_MAX_C10},
    {"lights_cut_c10", HV_MAX_TEMP_MIN_C10, HV_LIGHTS_CUT_MAX_C10}, {"max_rh", HV_MAX_RH_MIN, HV_MAX_RH_MAX},
    {"vpd_on", 0, 1}, {"vpd_day_x100", HV_VPD_MIN_X100, HV_VPD_MAX_X100},
    {"vpd_night_x100", HV_VPD_MIN_X100, HV_VPD_MAX_X100}, {"leaf_offset_c10", 0, HV_LEAF_OFFSET_MAX_C10},
    {"settle_temp_c10", 0, HV_SETTLE_RATE_MAX}, {"settle_rh_x10", 0, HV_SETTLE_RATE_MAX},
    {"settle_s", 0, HV_SETTLE_MAX_S},
};

static int find_key(const key_t_ *keys, int n, const char *key)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(keys[i].key, key) == 0) return i;
    }
    return -1;
}

/* Every running outlet in the area still fits it. */
static bool area_outlets_fit(const hv_climate_cfg_t *cfg, int area, const hv_area_cfg_t *a)
{
    for (int i = 0; i < cfg->noutlets; i++) {
        const hv_outlet_cfg_t *o = &cfg->outlet[i];
        if (o->area == area && o->mode != HV_MODE_OFF && !outlet_fits(o, a)) return false;
    }
    return true;
}

hv_reason_t hv_area_set(hv_climate_t *c, int area, const char *key, int32_t v)
{
    if (area < 0 || area >= c->cfg.nareas) return HV_R_BAD_ARGS;
    int k = find_key(AREA_KEYS, (int)(sizeof AREA_KEYS / sizeof AREA_KEYS[0]), key);
    if (k < 0) return HV_R_BAD_ARGS;
    if (!in_range(v, AREA_KEYS[k].lo, AREA_KEYS[k].hi)) return k == 0 || k == 7 ? HV_R_BAD_ARGS : HV_R_OVER_LIMIT;
    hv_area_cfg_t t = c->cfg.area[area];
    switch (k) {
    case 0: t.enabled = v != 0; break;
    case 1: t.phase = (uint8_t)v; break;
    case 2: t.light_on_min = (uint16_t)v; break;
    case 3: t.light_min = (uint16_t)v; break;
    case 4: t.max_temp_c10 = (int16_t)v; break;
    case 5: t.lights_cut_c10 = (int16_t)v; break;
    case 6: t.max_rh = (uint8_t)v; break;
    case 7: t.vpd_on = v != 0; break;
    case 8: t.vpd_day_x100 = (uint16_t)v; break;
    case 9: t.vpd_night_x100 = (uint16_t)v; break;
    case 10: t.leaf_offset_c10 = (uint8_t)v; break;
    case 11: t.settle_temp_c10 = (uint8_t)v; break;
    case 12: t.settle_rh_x10 = (uint8_t)v; break;
    default: t.settle_s = (uint16_t)v; break;
    }
    if (!area_ok(&t) || !area_outlets_fit(&c->cfg, area, &t)) return HV_R_OVER_LIMIT;
    c->cfg.area[area] = t;
    return HV_OK;
}

static const key_t_ OUTLET_KEYS[] = {
    {"role", 0, HV_ROLES - 1}, {"mode", 0, HV_MODES - 1}, {"reading", 0, HV_READS - 1},
    {"day_set", 0, HV_SET_CO2_MAX}, {"night_set", 0, HV_SET_CO2_MAX}, {"band", 0, HV_BAND_CO2_MAX},
    {"fan_mode", 0, HV_FAN_MODES - 1}, {"fan_on_min", 1, 60}, {"fan_off_min", 0, 60}, {"fresh_air_min", 0, 60},
    {"watts_min", 0, HV_WATTS_MAX}, {"watts_max", 0, HV_WATTS_MAX}, {"max_on_min", 0, HV_ON_ALARM_MAX_MIN},
};

hv_reason_t hv_outlet_set(hv_climate_t *c, int outlet, const char *key, int32_t v)
{
    if (outlet < 0 || outlet >= c->cfg.noutlets) return HV_R_BAD_ARGS;
    int k = find_key(OUTLET_KEYS, (int)(sizeof OUTLET_KEYS / sizeof OUTLET_KEYS[0]), key);
    if (k < 0) return HV_R_BAD_ARGS;
    if (!in_range(v, OUTLET_KEYS[k].lo, OUTLET_KEYS[k].hi)) return HV_R_OVER_LIMIT;
    hv_outlet_cfg_t t = c->cfg.outlet[outlet];
    const hv_area_cfg_t *a = &c->cfg.area[t.area];
    switch (k) {
    case 0: {
        uint8_t mode = t.mode;
        hv_outlet_set_role(&t, (uint8_t)v, a->phase);
        t.mode = mode;
        break;
    }
    case 1: t.mode = (uint8_t)v; break;
    case 2:
        if (t.role != HV_ROLE_EXHAUST) return v == t.reading ? HV_OK : HV_R_BAD_ARGS;   /* fixed by its role */
        t.reading = (uint8_t)v;
        exhaust_defaults(&t, &PRESETS[a->phase < HV_PHASES ? a->phase : HV_PHASE_OTHER]);
        break;
    case 3: t.day_set = v; break;
    case 4: t.night_set = v; break;
    case 5: t.band = v; break;
    case 6: t.fan_mode = (uint8_t)v; break;
    case 7: t.fan_on_min = (uint8_t)v; break;
    case 8: t.fan_off_min = (uint8_t)v; break;
    case 9: t.fresh_air_min = (uint8_t)v; break;
    case 10: t.watts_min = (uint16_t)v; break;
    case 11: t.watts_max = (uint16_t)v; break;
    default: t.max_on_min = (uint16_t)v; break;
    }
    if (!outlet_ok(&t) || (t.mode != HV_MODE_OFF && !outlet_fits(&t, a))) return HV_R_OVER_LIMIT;
    c->cfg.outlet[outlet] = t;
    return HV_OK;
}

static bool name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n < 1 || n >= HV_NAME_LEN) return false;
    for (const char *p = name; *p; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\') return false;
    }
    return true;
}

hv_reason_t hv_area_set_name(hv_climate_t *c, int area, const char *name)
{
    if (area < 0 || area >= c->cfg.nareas || !name_ok(name)) return HV_R_BAD_ARGS;
    strcpy(c->cfg.area[area].name, name);
    return HV_OK;
}

hv_reason_t hv_outlet_set_name(hv_climate_t *c, int outlet, const char *name)
{
    if (outlet < 0 || outlet >= c->cfg.noutlets || !name_ok(name)) return HV_R_BAD_ARGS;
    strcpy(c->cfg.outlet[outlet].name, name);
    return HV_OK;
}

hv_reason_t hv_area_load_preset(hv_climate_t *c, int area, int32_t phase)
{
    if (area < 0 || area >= c->cfg.nareas || phase < 0 || phase >= HV_PHASES) return HV_R_BAD_ARGS;
    hv_area_preset(&c->cfg, area, (uint8_t)phase);
    return HV_OK;
}

/* ---- rules ---- */

/* What a source's value may be compared with. */
static void src_limits(int src, int32_t *lo, int32_t *hi)
{
    switch (src) {
    case HV_SRC_TEMP: *lo = -400; *hi = 850; break;
    case HV_SRC_RH: *lo = 0; *hi = 1000; break;
    case HV_SRC_CO2: *lo = 0; *hi = 40000; break;
    case HV_SRC_VPD: *lo = 0; *hi = 1000; break;
    case HV_SRC_TEMP_RATE:
    case HV_SRC_RH_RATE: *lo = -500; *hi = 500; break;
    case HV_SRC_WATTS: *lo = 0; *hi = HV_WATTS_MAX; break;
    case HV_SRC_MOISTURE: *lo = 0; *hi = 100; break;
    default: *lo = 0; *hi = 1; break;   /* day, outlet_on */
    }
}

bool hv_rule_ok(const hv_climate_cfg_t *cfg, const hv_rule_t *r)
{
    if (r->outlet >= cfg->noutlets || r->action >= HV_RULE_ACTS || r->nconds < 1 || r->nconds > HV_RULE_CONDS ||
        r->hold_s > HV_RULE_HOLD_MAX_S) {
        return false;
    }
    for (int k = 0; k < r->nconds; k++) {
        const hv_cond_t *q = &r->cond[k];
        if (q->src >= HV_SRCS || q->op >= HV_OPS) return false;
        bool flag = q->src == HV_SRC_DAY || q->src == HV_SRC_OUTLET_ON;
        if (flag != (q->op == HV_OP_IS)) return false;          /* on/off readings take "is", numbers don't */
        int32_t lo, hi;
        src_limits(q->src, &lo, &hi);
        if (!in_range(q->value, lo, hi) || !in_range(q->band, 0, hi - lo) || (flag && q->band != 0)) return false;
        switch (q->src) {
        case HV_SRC_OUTLET_ON:
        case HV_SRC_WATTS:
            /* reading its own outlet could latch it on or off for good */
            if (q->of >= cfg->noutlets || q->of == r->outlet) return false;
            break;
        case HV_SRC_MOISTURE:
            if (q->of >= HV_ZONES_MAX) return false;
            break;
        default:
            if (q->of >= cfg->nareas) return false;
            break;
        }
    }
    return true;
}

hv_reason_t hv_rule_set(hv_climate_t *c, int n, const hv_rule_t *r)
{
    if (n < 0 || n > c->cfg.nrules || n >= HV_RULES_MAX || !hv_rule_ok(&c->cfg, r)) return HV_R_BAD_ARGS;
    hv_rule_t t = *r;
    for (int k = t.nconds; k < HV_RULE_CONDS; k++) memset(&t.cond[k], 0, sizeof t.cond[k]);
    c->cfg.rule[n] = t;
    c->rule_rt[n] = (hv_rule_rt_t){0};
    if (n == c->cfg.nrules) c->cfg.nrules++;
    return HV_OK;
}

hv_reason_t hv_rule_clear(hv_climate_t *c, int n)
{
    if (n < 0 || n >= c->cfg.nrules) return HV_R_BAD_ARGS;
    for (int i = n; i + 1 < c->cfg.nrules; i++) {
        c->cfg.rule[i] = c->cfg.rule[i + 1];
        c->rule_rt[i] = c->rule_rt[i + 1];
    }
    c->cfg.nrules--;
    memset(&c->cfg.rule[c->cfg.nrules], 0, sizeof c->cfg.rule[0]);
    c->rule_rt[c->cfg.nrules] = (hv_rule_rt_t){0};
    return HV_OK;
}

static double svp_kpa(double t_c) { return 0.6108 * exp(17.27 * t_c / (t_c + 237.3)); }

int hv_vpd_x100(int temp_c10, int rh_x10, int leaf_offset_c10)
{
    double t = temp_c10 / 10.0, leaf = t - leaf_offset_c10 / 10.0;
    return (int)lround((svp_kpa(leaf) - svp_kpa(t) * rh_x10 / 1000.0) * 100.0);
}

/* The humidity, tenths of a %, that gives vpd at temp_c10. */
static int rh_for_vpd(int temp_c10, int vpd_x100, int leaf_offset_c10)
{
    double t = temp_c10 / 10.0, leaf = t - leaf_offset_c10 / 10.0;
    return (int)lround((svp_kpa(leaf) - vpd_x100 / 100.0) / svp_kpa(t) * 1000.0);
}

/* ---- running ---- */

static uint32_t min_on_s(int role)
{
    switch (role) {
    case HV_ROLE_AC:
    case HV_ROLE_DEHUMIDIFIER: return HV_COMPRESSOR_MIN_ON_S;
    case HV_ROLE_HEATER: return HV_HEATER_MIN_S;
    case HV_ROLE_HUMIDIFIER: return HV_WATER_DEV_MIN_S;
    case HV_ROLE_EXHAUST: return HV_EXHAUST_MIN_S;
    default: return 0;
    }
}

static uint32_t min_off_s(int role)
{
    switch (role) {
    case HV_ROLE_AC:
    case HV_ROLE_DEHUMIDIFIER: return HV_COMPRESSOR_MIN_OFF_S;
    case HV_ROLE_HEATER: return HV_HEATER_MIN_S;
    case HV_ROLE_HUMIDIFIER: return HV_WATER_DEV_MIN_S;
    case HV_ROLE_EXHAUST: return HV_EXHAUST_MIN_S;
    default: return 0;
    }
}

/* Reasons that turn an outlet off at once, whatever its minimum on time:
 * everything but its own target, schedule or fresh air. */
static bool urgent_off(uint8_t why)
{
    return why != HV_WHY_TARGET && why != HV_WHY_SCHEDULE && why != HV_WHY_FRESH_AIR && why != HV_WHY_MIN_TIME &&
           why != HV_WHY_RULE;
}

void hv_climate_init(hv_climate_t *c, const hv_climate_cfg_t *cfg, uint32_t now_s)
{
    memset(c, 0, sizeof *c);
    c->cfg = *cfg;
    hv_climate_sanitize(&c->cfg);
    for (int i = 0; i < HV_OUTLETS_MAX; i++) c->rt[i] = (hv_outlet_rt_t){false, HV_WHY_AREA_OFF, now_s, -1};
    for (int a = 0; a < HV_AREAS_MAX; a++) c->area_rt[a].rh_target_x10 = -1;
}

static bool lights_scheduled(const hv_area_cfg_t *a, int minute, bool *clock_missing)
{
    *clock_missing = false;
    if (a->light_min == 0) return false;
    if (a->light_min >= 1440) return true;
    if (minute < 0) {
        *clock_missing = true;
        return false;
    }
    int since_on = (minute - a->light_on_min + 1440) % 1440;
    return since_on < a->light_min;
}

/* A thermostat with a dead band: turns on past `on_at`, off back at `off_at`. */
static bool band(bool now_on, int32_t value, int32_t on_at, int32_t off_at, bool rising)
{
    if (rising) return now_on ? value > off_at : value >= on_at;
    return now_on ? value < off_at : value <= on_at;
}

typedef struct { bool on; uint8_t why; int8_t rule; } want_t;   /* rule: when why is HV_WHY_RULE */

/* What one outlet wants before interlocks and minimum times. */
static want_t outlet_want(const hv_climate_t *c, int i, const hv_clim_snap_t *s, bool no_clock)
{
    const hv_outlet_cfg_t *o = &c->cfg.outlet[i];
    const hv_area_cfg_t *a = &c->cfg.area[o->area];
    const hv_area_rt_t *art = &c->area_rt[o->area];
    const hv_air_reading_t *air = &s->air[o->area];
    if (o->area >= c->cfg.nareas || !a->enabled) return (want_t){false, HV_WHY_AREA_OFF, -1};

    bool ok = art->air_ok;
    bool hot = ok && air->temp_c10 >= a->max_temp_c10;
    bool humid = ok && air->rh_x10 >= a->max_rh * 10;
    bool cooling = o->role == HV_ROLE_AC || o->role == HV_ROLE_EXHAUST || o->role == HV_ROLE_FAN ||
                   o->role == HV_ROLE_DEHUMIDIFIER;
    bool now_on = c->rt[i].on;

    /* Safety first: these hold in every mode. */
    if (art->heat_cut && !cooling) return (want_t){false, HV_WHY_TOO_HOT, -1};
    switch (o->role) {
    case HV_ROLE_HEATER:
        if (!ok) return (want_t){false, HV_WHY_NO_AIR, -1};
        if (s->leak) return (want_t){false, HV_WHY_LEAK, -1};
        if (s->stopped) return (want_t){false, HV_WHY_STOPPED, -1};
        if (hot) return (want_t){false, HV_WHY_TOO_HOT, -1};
        break;
    case HV_ROLE_HUMIDIFIER:
        if (!ok) return (want_t){false, HV_WHY_NO_AIR, -1};
        if (s->leak) return (want_t){false, HV_WHY_LEAK, -1};
        if (s->stopped) return (want_t){false, HV_WHY_STOPPED, -1};
        if (humid) return (want_t){false, HV_WHY_TOO_HUMID, -1};
        break;
    case HV_ROLE_AC:
        if (hot) return (want_t){true, HV_WHY_TOO_HOT, -1};
        break;
    case HV_ROLE_DEHUMIDIFIER:
        if (humid) return (want_t){true, HV_WHY_TOO_HUMID, -1};
        break;
    case HV_ROLE_EXHAUST:
        if (!ok) return (want_t){true, HV_WHY_NO_AIR, -1};
        if (hot) return (want_t){true, HV_WHY_TOO_HOT, -1};
        if (humid) return (want_t){true, HV_WHY_TOO_HUMID, -1};
        break;
    case HV_ROLE_FAN:
        if (!ok) return (want_t){true, HV_WHY_NO_AIR, -1};
        if (hot) return (want_t){true, HV_WHY_TOO_HOT, -1};
        break;
    default: break;
    }

    if (o->mode == HV_MODE_ON) return (want_t){true, HV_WHY_HAND, -1};
    if (o->mode == HV_MODE_OFF) return (want_t){false, HV_WHY_HAND, -1};

    for (int k = 0; k < c->cfg.nrules; k++) {   /* the first rule that applies, in the list's order */
        const hv_rule_t *r = &c->cfg.rule[k];
        if (r->on && r->outlet == i && c->rule_rt[k].applies) {
            return (want_t){r->action == HV_ACT_RULE_ON, HV_WHY_RULE, (int8_t)k};
        }
    }

    int32_t set = art->day ? o->day_set : o->night_set;
    bool follows_rh = o->role == HV_ROLE_HUMIDIFIER || o->role == HV_ROLE_DEHUMIDIFIER ||
                      (o->role == HV_ROLE_EXHAUST && o->reading == HV_READ_RH);
    if (follows_rh && a->vpd_on && art->rh_target_x10 >= 0) set = art->rh_target_x10;
    int32_t value = o->reading == HV_READ_RH ? air->rh_x10 : o->reading == HV_READ_CO2 ? air->co2_x10 : air->temp_c10;
    switch (o->role) {
    case HV_ROLE_LIGHT:
        if (no_clock) return (want_t){false, HV_WHY_NO_CLOCK, -1};
        return (want_t){art->day, HV_WHY_SCHEDULE, -1};
    case HV_ROLE_HEATER:
    case HV_ROLE_HUMIDIFIER: return (want_t){band(now_on, value, set - o->band, set, false), HV_WHY_TARGET, -1};
    case HV_ROLE_AC:
    case HV_ROLE_DEHUMIDIFIER:
        if (!ok) return (want_t){false, HV_WHY_NO_AIR, -1};
        return (want_t){band(now_on, value, set + o->band, set, true), HV_WHY_TARGET, -1};
    case HV_ROLE_EXHAUST: {
        bool have = !(o->reading == HV_READ_CO2 && air->co2_x10 < 0);
        bool target_on = c->rt[i].why == HV_WHY_TARGET && now_on;
        if (have && band(target_on, value, set + o->band, set, true)) return (want_t){true, HV_WHY_TARGET, -1};
        int min_of_hour = s->minute >= 0 ? s->minute % 60 : (int)((s->now_s / 60) % 60);
        return (want_t){min_of_hour < o->fresh_air_min, HV_WHY_FRESH_AIR, -1};
    }
    case HV_ROLE_FAN:
        if (o->fan_mode == HV_FAN_WITH_LIGHTS) return (want_t){art->day, HV_WHY_SCHEDULE, -1};
        if (o->fan_mode == HV_FAN_CYCLE) {
            uint32_t period = (uint32_t)(o->fan_on_min + o->fan_off_min) * 60u;
            return (want_t){s->now_s % period < (uint32_t)o->fan_on_min * 60u, HV_WHY_SCHEDULE, -1};
        }
        return (want_t){true, HV_WHY_SCHEDULE, -1};
    default: return (want_t){false, HV_WHY_HAND, -1};   /* other: only by hand */
    }
}

static void apply(hv_climate_t *c, int i, want_t w, const hv_clim_snap_t *s)
{
    hv_outlet_rt_t *rt = &c->rt[i];
    int role = c->cfg.outlet[i].role;
    uint32_t held = s->now_s - rt->since_s;
    bool turn_on = w.on && !rt->on, turn_off = !w.on && rt->on;
    if (turn_on && held < min_off_s(role)) {
        rt->why = HV_WHY_MIN_TIME;
        rt->rule = -1;
        return;
    }
    if (turn_off && !urgent_off(w.why) && held < min_on_s(role)) {
        rt->why = HV_WHY_MIN_TIME;
        rt->rule = -1;
        return;
    }
    if (turn_on || turn_off) rt->since_s = s->now_s;
    rt->on = w.on;
    rt->why = w.why;
    rt->rule = w.why == HV_WHY_RULE ? w.rule : -1;
}

/* Is any outlet of this role in the area on (now), or wanted on this step? */
static bool any_on(const hv_climate_t *c, int area, int role, const want_t *w, bool wanted)
{
    for (int j = 0; j < c->cfg.noutlets; j++) {
        if (c->cfg.outlet[j].area == area && c->cfg.outlet[j].role == role && (wanted ? w[j].on : c->rt[j].on)) {
            return true;
        }
    }
    return false;
}

/* One sample a minute while the air reads; rates over up to the last
 * HV_RATE_WINDOW_MIN minutes, once there are two minutes of them. */
static void track_rates(hv_area_rt_t *art, const hv_air_reading_t *air, uint32_t now_s)
{
    enum { N = HV_RATE_WINDOW_MIN + 1 };
    if (!art->air_ok) {
        art->hist_n = 0;
        art->rate_ok = false;
        return;
    }
    uint32_t minute = now_s / 60;
    if (art->hist_n == 0 || minute != art->hist_min) {
        art->hist_at = (uint8_t)((art->hist_at + 1) % N);
        art->hist_t[art->hist_at] = air->temp_c10;
        art->hist_rh[art->hist_at] = air->rh_x10;
        art->hist_min = minute;
        if (art->hist_n < N) art->hist_n++;
    }
    art->rate_ok = art->hist_n >= 3;
    if (!art->rate_ok) return;
    int span = art->hist_n - 1, oldest = (art->hist_at + N - span) % N;
    art->temp_rate = (int16_t)lround((double)(air->temp_c10 - art->hist_t[oldest]) / span);
    art->rh_rate = (int16_t)lround((double)(air->rh_x10 - art->hist_rh[oldest]) / span);
}

/* A source's value now; false when it has none (no good air reading, no CO2
 * sensor, a plug that doesn't measure, a zone with no working probe). */
static bool src_value(const hv_climate_t *c, const hv_clim_snap_t *s, const hv_cond_t *q, int32_t *v)
{
    const hv_area_rt_t *art = q->of < HV_AREAS_MAX ? &c->area_rt[q->of] : NULL;
    const hv_air_reading_t *air = q->of < HV_AREAS_MAX ? &s->air[q->of] : NULL;
    switch (q->src) {
    case HV_SRC_TEMP: *v = air ? air->temp_c10 : 0; return art && art->air_ok;
    case HV_SRC_RH: *v = air ? air->rh_x10 : 0; return art && art->air_ok;
    case HV_SRC_CO2: *v = air ? air->co2_x10 / 10 : 0; return art && art->air_ok && air->co2_x10 >= 0;
    case HV_SRC_VPD: *v = art ? art->vpd_x100 : 0; return art && art->vpd_ok;
    case HV_SRC_TEMP_RATE: *v = art ? art->temp_rate : 0; return art && art->rate_ok;
    case HV_SRC_RH_RATE: *v = art ? art->rh_rate : 0; return art && art->rate_ok;
    case HV_SRC_DAY: *v = art ? art->day : 0; return art != NULL;
    case HV_SRC_OUTLET_ON: *v = q->of < HV_OUTLETS_MAX && c->rt[q->of].on; return q->of < HV_OUTLETS_MAX;
    case HV_SRC_WATTS:
        if (q->of >= HV_OUTLETS_MAX || isnan(s->watts[q->of])) return false;
        *v = (int32_t)lroundf(s->watts[q->of]);
        return true;
    case HV_SRC_MOISTURE:
        if (q->of >= HV_ZONES_MAX || s->moisture[q->of] < 0) return false;
        *v = s->moisture[q->of];
        return true;
    default: return false;
    }
}

static bool cond_holds(const hv_cond_t *q, bool was, int32_t v)
{
    switch (q->op) {
    case HV_OP_ABOVE: return was ? v > q->value - q->band : v >= q->value;
    case HV_OP_BELOW: return was ? v < q->value + q->band : v <= q->value;
    default: return v == q->value;
    }
}

/* Each rule against the outlets' states from the last step, so a rule that
 * reads another rule's outlet sees it one step later and two rules can't
 * flip each other within a step. */
static void eval_rules(hv_climate_t *c, const hv_clim_snap_t *s)
{
    for (int k = 0; k < c->cfg.nrules; k++) {
        const hv_rule_t *r = &c->cfg.rule[k];
        hv_rule_rt_t *rr = &c->rule_rt[k];
        bool all = r->on;
        for (int q = 0; q < r->nconds && q < HV_RULE_CONDS; q++) {
            int32_t v = 0;
            bool has = src_value(c, s, &r->cond[q], &v);
            rr->cond[q] = has && cond_holds(&r->cond[q], rr->cond[q], v);
            all = all && rr->cond[q];
        }
        if (all) {
            if (!rr->applies) rr->since_s = s->now_s;
            rr->applies = true;
        } else if (rr->applies && r->on && s->now_s - rr->since_s < r->hold_s) {
            /* held: applies until its hold time is up */
        } else {
            rr->applies = false;
        }
    }
}

void hv_climate_step(hv_climate_t *c, const hv_clim_snap_t *s)
{
    bool no_clock[HV_AREAS_MAX] = {false};
    for (int a = 0; a < c->cfg.nareas && a < HV_AREAS_MAX; a++) {
        const hv_area_cfg_t *ac = &c->cfg.area[a];
        hv_area_rt_t *art = &c->area_rt[a];
        const hv_air_reading_t *air = &s->air[a];
        art->air_ok = air->ok && air->age_s <= HV_AIR_MAX_AGE_S;
        art->day = lights_scheduled(ac, s->minute, &no_clock[a]);
        if (!ac->enabled) {
            art->heat_cut = false;
        } else if (art->air_ok && air->temp_c10 >= ac->lights_cut_c10 && !art->heat_cut) {
            art->heat_cut = true;
            art->heat_cut_s = s->now_s;
        } else if (art->heat_cut && art->air_ok && air->temp_c10 < ac->max_temp_c10 &&
                   s->now_s - art->heat_cut_s >= HV_LIGHTS_CUT_HOLD_S) {
            art->heat_cut = false;
        }
        track_rates(art, air, s->now_s);
        art->vpd_ok = art->air_ok;
        art->vpd_x100 = art->air_ok ? (int16_t)hv_vpd_x100(air->temp_c10, air->rh_x10, ac->leaf_offset_c10) : 0;
        art->rh_target_x10 = -1;
        if (ac->vpd_on && art->air_ok) {
            int t = rh_for_vpd(air->temp_c10, art->day ? ac->vpd_day_x100 : ac->vpd_night_x100, ac->leaf_offset_c10);
            art->rh_target_x10 = (int16_t)clampi(t, HV_SET_RH_MIN, ac->max_rh * 10 - 20 < HV_SET_RH_MAX
                                                                         ? ac->max_rh * 10 - 20 : HV_SET_RH_MAX);
        }
        bool fast = art->rate_ok &&
                    ((ac->settle_temp_c10 && abs(art->temp_rate) >= ac->settle_temp_c10) ||
                     (ac->settle_rh_x10 && abs(art->rh_rate) >= ac->settle_rh_x10));
        if (fast && !art->settling) art->settle_since_s = s->now_s;
        art->settling = fast;
    }
    eval_rules(c, s);

    want_t w[HV_OUTLETS_MAX];
    for (int i = 0; i < c->cfg.noutlets; i++) {
        int area = c->cfg.outlet[i].area < HV_AREAS_MAX ? c->cfg.outlet[i].area : 0;
        w[i] = outlet_want(c, i, s, no_clock[area]);
        /* A fast swing: nothing starts on its setpoint or a rule until it
         * settles or the area's settle time is up. */
        const hv_area_rt_t *art = &c->area_rt[area];
        if (art->settling && s->now_s - art->settle_since_s < c->cfg.area[area].settle_s && w[i].on && !c->rt[i].on &&
            (w[i].why == HV_WHY_TARGET || w[i].why == HV_WHY_RULE)) {
            w[i] = (want_t){false, HV_WHY_SETTLING, -1};
        }
    }

    /* Opposites never together in one area: cooling and drying win when both
     * are wanted, and neither side starts while the other is still on. */
    for (int i = 0; i < c->cfg.noutlets; i++) {
        int area = c->cfg.outlet[i].area, role = c->cfg.outlet[i].role;
        if (!w[i].on) continue;
        if (role == HV_ROLE_HEATER &&
            (any_on(c, area, HV_ROLE_AC, w, true) || any_on(c, area, HV_ROLE_AC, w, false))) {
            w[i] = (want_t){false, HV_WHY_INTERLOCK, -1};
        }
        if (role == HV_ROLE_HUMIDIFIER &&
            (any_on(c, area, HV_ROLE_DEHUMIDIFIER, w, true) || any_on(c, area, HV_ROLE_DEHUMIDIFIER, w, false))) {
            w[i] = (want_t){false, HV_WHY_INTERLOCK, -1};
        }
    }
    /* Heaters and humidifiers first, so one turned off above is off before
     * its opposite starts; an opposite still on (held by its minimum on
     * time) makes the compressor wait. */
    for (int i = 0; i < c->cfg.noutlets; i++) {
        int role = c->cfg.outlet[i].role;
        if (role == HV_ROLE_HEATER || role == HV_ROLE_HUMIDIFIER) apply(c, i, w[i], s);
    }
    for (int i = 0; i < c->cfg.noutlets; i++) {
        int area = c->cfg.outlet[i].area, role = c->cfg.outlet[i].role;
        if (role == HV_ROLE_HEATER || role == HV_ROLE_HUMIDIFIER) continue;
        if (w[i].on && !c->rt[i].on &&
            ((role == HV_ROLE_AC && any_on(c, area, HV_ROLE_HEATER, w, false)) ||
             (role == HV_ROLE_DEHUMIDIFIER && any_on(c, area, HV_ROLE_HUMIDIFIER, w, false)))) {
            c->rt[i].why = HV_WHY_INTERLOCK;
            c->rt[i].rule = -1;
            continue;
        }
        apply(c, i, w[i], s);
    }
}

uint8_t hv_outlet_alarms(const hv_climate_t *c, int i, float watts, uint32_t now_s)
{
    const hv_outlet_cfg_t *o = &c->cfg.outlet[i];
    const hv_outlet_rt_t *rt = &c->rt[i];
    uint8_t bits = 0;
    uint32_t on_for = rt->on ? now_s - rt->since_s : 0;
    if (!isnan(watts)) {
        if (rt->on && o->watts_min && watts < o->watts_min && on_for >= HV_NO_POWER_GRACE_S) bits |= HV_ALARM_NO_POWER;
        if (o->watts_max && watts > o->watts_max) bits |= HV_ALARM_OVER_POWER;
    }
    if (rt->on && o->max_on_min && on_for >= (uint32_t)o->max_on_min * 60u) bits |= HV_ALARM_ON_TOO_LONG;
    return bits;
}
