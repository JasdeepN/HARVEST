#include "hv_ctrl.h"

#include <stdlib.h>
#include <string.h>

static int32_t clamp_i(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

bool hv_cfg_sanitize(hv_board_cfg_t *b)
{
    hv_board_cfg_t before = *b;
    b->nzones = (uint8_t)clamp_i(b->nzones, 0, HV_ZONES_MAX);
    b->nreservoirs = (uint8_t)clamp_i(b->nreservoirs, 0, HV_RESERVOIRS_MAX);
    b->nsensors = (uint8_t)clamp_i(b->nsensors, 0, HV_SENSORS_MAX);
    b->max_pumps_at_once = (uint8_t)clamp_i(b->max_pumps_at_once, 1, HV_PUMPS_AT_ONCE_MAX);
    for (int k = 0; k < b->nsensors; k++) {
        b->sensor[k].type = (uint8_t)clamp_i(b->sensor[k].type, HV_SENS_CAPACITIVE, HV_SENS_TENSIOMETER);
    }
    for (int r = 0; r < b->nreservoirs; r++) {
        b->res[r].name[HV_NAME_LEN - 1] = '\0';
    }
    for (int i = 0; i < b->nzones; i++) {
        hv_zone_cfg_t *z = &b->zone[i];
        z->name[HV_NAME_LEN - 1] = '\0';
        z->water_below_pct = (uint8_t)clamp_i(z->water_below_pct, 0, 100);
        z->dose_s = (uint16_t)clamp_i(z->dose_s, HV_DOSE_S_MIN, HV_DOSE_S_MAX);
        z->soak_s = (uint32_t)clamp_i((int32_t)z->soak_s, HV_SOAK_S_MIN, HV_SOAK_S_MAX);
        z->hour_from = (int8_t)clamp_i(z->hour_from, 0, 23);
        z->hour_to = (int8_t)clamp_i(z->hour_to, 0, 23);
        z->max_doses_day = (uint8_t)clamp_i(z->max_doses_day, 1, HV_DOSES_DAY_MAX);
        z->no_rise_limit = (uint8_t)clamp_i(z->no_rise_limit, 1, HV_NO_RISE_LIMIT_MAX);
        z->min_rise_pct = (uint8_t)clamp_i(z->min_rise_pct, 1, HV_MIN_RISE_PCT_MAX);
        z->disagree_pct = (uint8_t)clamp_i(z->disagree_pct, HV_DISAGREE_PCT_MIN, HV_DISAGREE_PCT_MAX);
        z->nsensors = (uint8_t)clamp_i(z->nsensors, 0, HV_ZONE_SENSORS_MAX);

        /* Wiring that can't work switches the zone off rather than guessing. */
        bool wired = z->reservoir < b->nreservoirs && z->pump_out >= 0 && z->pump_out < HV_OUTPUTS_MAX &&
                     z->valve_out >= -1 && z->valve_out < HV_OUTPUTS_MAX && z->valve_out != z->pump_out &&
                     z->nsensors > 0;
        for (int k = 0; k < z->nsensors; k++) {
            wired = wired && z->sensor[k] < b->nsensors;
        }
        /* A shared pump needs a valve on every zone it feeds, or one dose
         * would water every zone on that pump. */
        for (int j = 0; j < b->nzones && wired; j++) {
            if (j != i && b->zone[j].pump_out == z->pump_out &&
                (z->valve_out < 0 || b->zone[j].valve_out < 0 || b->zone[j].reservoir != z->reservoir)) {
                wired = false;
            }
        }
        /* A channel is a pump or a valve, never both. */
        for (int j = 0; j < b->nzones && wired; j++) {
            if (b->zone[j].valve_out >= 0 && b->zone[j].valve_out == z->pump_out) {
                wired = false;
            }
            if (j != i && z->valve_out >= 0 &&
                (b->zone[j].valve_out == z->valve_out || b->zone[j].pump_out == z->valve_out)) {
                wired = false;
            }
        }
        if (!wired) {
            z->enabled = false;
        }
    }
    return memcmp(&before, b, sizeof before) != 0;
}

int hv_sensor_pct(const hv_sensor_cfg_t *cal, hv_reading_t r)
{
    int64_t span = (int64_t)cal->cal_dry - cal->cal_wet;   /* either sign: wetter can read higher or lower */
    if (!r.ok || r.age_s > HV_READING_MAX_AGE_S || r.raw < cal->valid_min || r.raw > cal->valid_max ||
        llabs(span) < HV_CAL_SPAN_MIN) {
        return -1;
    }
    int64_t raw = r.raw;
    if (cal->temp_coeff != 0 && r.temp_c10 != HV_TEMP_UNKNOWN) {
        /* back to what the probe would read at its calibration temperature */
        raw -= (int64_t)cal->temp_coeff * (r.temp_c10 - cal->temp_ref_c10) / 10;
    }
    /* percent wet: 0 at the dry point, 100 at the wet point */
    int64_t pct = ((int64_t)cal->cal_dry - raw) * 100 / span;
    return pct < 0 ? 0 : (pct > 100 ? 100 : (int)pct);
}

static int zone_readings(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone, int *vals)
{
    const hv_zone_cfg_t *z = &c->cfg.zone[zone];
    int n = 0;
    for (int k = 0; k < z->nsensors; k++) {
        int si = z->sensor[k];
        if (si >= c->cfg.nsensors) {
            continue;
        }
        int pct = hv_sensor_pct(&c->cfg.sensor[si], s->sensor[si]);
        if (pct >= 0) {
            vals[n++] = pct;
        }
    }
    return n;
}

int hv_zone_sensors_ok(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone)
{
    int vals[HV_ZONE_SENSORS_MAX];
    return zone_readings(c, s, zone, vals);
}

static void sort_small(int *v, int n)
{
    for (int a = 1; a < n; a++) {
        for (int b = a; b > 0 && v[b - 1] > v[b]; b--) {
            int t = v[b];
            v[b] = v[b - 1];
            v[b - 1] = t;
        }
    }
}

bool hv_zone_disagree(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone)
{
    int v[HV_ZONE_SENSORS_MAX];
    int n = zone_readings(c, s, zone, v);
    if (n < 2) {
        return false;
    }
    sort_small(v, n);
    return v[n - 1] - v[0] > c->cfg.zone[zone].disagree_pct;
}

int hv_zone_pct(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone)
{
    int v[HV_ZONE_SENSORS_MAX];
    int n = zone_readings(c, s, zone, v);
    if (n == 0) {
        return -1;
    }
    sort_small(v, n);
    if (n == 2) {
        /* No middle to take: trust the pair only when it agrees, else the wetter */
        return v[1] - v[0] > c->cfg.zone[zone].disagree_pct ? v[1] : (v[0] + v[1]) / 2;
    }
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

static void emit(hv_ctrl_t *c, hv_ev_type_t t, int zone, int32_t a, int32_t b, int32_t cc)
{
    if (c->nevents >= HV_EVENTS_MAX) {
        c->events_dropped = true;
        return;
    }
    c->events[c->nevents++] = (hv_event_t){.type = t, .zone = (int8_t)zone, .a = a, .b = b, .c = cc};
}

static void reset_day(hv_ctrl_t *c, int32_t day)
{
    memset(c->p.doses_today, 0, sizeof c->p.doses_today);
    memset(c->p.pump_s_today, 0, sizeof c->p.pump_s_today);
    c->p.day = day;
}

void hv_init(hv_ctrl_t *c, const hv_board_cfg_t *cfg, const hv_persist_t *restored, int32_t today)
{
    memset(c, 0, sizeof *c);
    c->cfg = *cfg;
    hv_cfg_sanitize(&c->cfg);
    if (restored) {
        c->p = *restored;
    }
    if (c->p.day != today) {
        reset_day(c, today);
    }
    for (int i = 0; i < c->cfg.nzones; i++) {
        c->rt[i].before_pct = -1;
        if (c->p.lock[i] != HV_LOCK_NONE) {
            c->rt[i].state = HV_Z_LOCKED;
        } else {
            c->rt[i].state = c->cfg.zone[i].enabled ? HV_Z_IDLE : HV_Z_OFF;
        }
    }
}

static bool leak_now(const hv_snapshot_t *s)
{
    return s->leak_fitted && s->leak != HV_NO;
}

bool hv_zone_blocked(const hv_ctrl_t *c, const hv_snapshot_t *s, int zone)
{
    return c->p.leak_latched || c->p.stopped || leak_now(s) ||
           s->res_low[c->cfg.zone[zone].reservoir] != HV_NO;
}

static bool in_hours(const hv_zone_cfg_t *z, int hour)
{
    if (hour < 0 || z->hour_from == z->hour_to) {
        return true;   /* no clock yet, or all day: the plants come first, the caps still hold */
    }
    if (z->hour_from < z->hour_to) {
        return hour >= z->hour_from && hour < z->hour_to;
    }
    return hour >= z->hour_from || hour < z->hour_to;
}

static bool caps_allow(const hv_ctrl_t *c, int i, int seconds)
{
    return c->p.doses_today[i] < c->cfg.zone[i].max_doses_day &&
           c->p.pump_s_today[i] + seconds <= HV_PUMP_S_DAY_MAX;
}

int hv_out_zone(const hv_ctrl_t *c, int channel)
{
    for (int i = 0; i < c->cfg.nzones; i++) {
        const hv_zone_cfg_t *z = &c->cfg.zone[i];
        if (c->rt[i].state == HV_Z_DOSING && (z->pump_out == channel || z->valve_out == channel)) {
            return i;
        }
    }
    return -1;
}

static int pumps_running(const hv_ctrl_t *c)
{
    int n = 0;
    for (int i = 0; i < c->cfg.nzones; i++) {
        n += c->rt[i].state == HV_Z_DOSING;
    }
    return n;   /* each dosing zone runs exactly one pump, and a pump serves one zone */
}

/* Room for this zone to start: its pump is free and the supply has room. */
static bool room_for(const hv_ctrl_t *c, int i)
{
    return hv_out_zone(c, c->cfg.zone[i].pump_out) < 0 && pumps_running(c) < c->cfg.max_pumps_at_once;
}

static void start_dose(hv_ctrl_t *c, const hv_snapshot_t *s, int i, int seconds, bool manual)
{
    hv_zone_rt_t *z = &c->rt[i];
    z->state = HV_Z_DOSING;
    z->started_s = s->now_s;
    z->until_s = s->now_s + (uint32_t)seconds;
    z->planned_s = (uint16_t)seconds;
    z->manual = manual;
    z->before_pct = (int8_t)hv_zone_pct(c, s, i);
    c->next_zone = (uint8_t)((i + 1) % c->cfg.nzones);
}

static void end_dose(hv_ctrl_t *c, const hv_snapshot_t *s, int i, bool cut_short)
{
    hv_zone_rt_t *z = &c->rt[i];
    uint32_t ran = s->now_s - z->started_s;
    if (ran > z->planned_s) {
        ran = z->planned_s;
    }
    c->p.doses_today[i]++;
    c->p.pump_s_today[i] = (uint16_t)(c->p.pump_s_today[i] + ran);
    z->dosed_once = true;
    z->last_dose_end_s = s->now_s;
    emit(c, HV_EV_DOSE_DONE, i, (int32_t)ran, z->manual, cut_short);
    z->state = HV_Z_SOAKING;
    z->until_s = s->now_s + c->cfg.zone[i].soak_s;
}

static void lock_zone(hv_ctrl_t *c, const hv_snapshot_t *s, int i, hv_lock_t why)
{
    if (c->p.lock[i] != HV_LOCK_NONE) {
        return;   /* the first reason stays until it's cleared */
    }
    if (c->rt[i].state == HV_Z_DOSING) {
        end_dose(c, s, i, true);
    }
    c->p.lock[i] = (uint8_t)why;
    c->rt[i].state = HV_Z_LOCKED;
    emit(c, HV_EV_LOCK, i, why, 0, 0);
}

/* True once every working sensor of the zone has a reading taken after the
 * dose ended. A battery node reports every few minutes, so at the end of the
 * soak its newest reading can still be from before the water went in; judged
 * on that, a dose that worked would count as "no rise". */
static bool readings_since_dose(const hv_ctrl_t *c, const hv_snapshot_t *s, int i)
{
    const hv_zone_cfg_t *z = &c->cfg.zone[i];
    uint32_t since = s->now_s - c->rt[i].last_dose_end_s;
    for (int k = 0; k < z->nsensors; k++) {
        int si = z->sensor[k];
        if (hv_sensor_pct(&c->cfg.sensor[si], s->sensor[si]) >= 0 && s->sensor[si].age_s > since) {
            return false;
        }
    }
    return true;
}

static void finish_soak(hv_ctrl_t *c, const hv_snapshot_t *s, int i)
{
    hv_zone_rt_t *z = &c->rt[i];
    const hv_zone_cfg_t *cfg = &c->cfg.zone[i];
    int after = hv_zone_pct(c, s, i);
    if (!z->manual && z->before_pct >= 0 && after >= 0) {
        bool rose = after >= z->before_pct + cfg->min_rise_pct;
        emit(c, HV_EV_SOAK_RESULT, i, z->before_pct, after, rose);
        if (rose) {
            c->p.no_rise_count[i] = 0;
        } else if (++c->p.no_rise_count[i] >= cfg->no_rise_limit) {
            lock_zone(c, s, i, HV_LOCK_NO_RISE);
            return;
        }
    }
    z->state = cfg->enabled ? HV_Z_IDLE : HV_Z_OFF;
}

static bool wants_auto_dose(const hv_ctrl_t *c, const hv_snapshot_t *s, int i)
{
    const hv_zone_cfg_t *z = &c->cfg.zone[i];
    if (c->rt[i].state != HV_Z_IDLE || !z->enabled || !in_hours(z, s->hour) ||
        !caps_allow(c, i, z->dose_s) || hv_zone_blocked(c, s, i)) {
        return false;
    }
    int pct = hv_zone_pct(c, s, i);
    return pct >= 0 && pct < z->water_below_pct;
}

static void drive_outputs(hv_ctrl_t *c, const hv_snapshot_t *s)
{
    memset(c->out, 0, sizeof c->out);
    for (int i = 0; i < c->cfg.nzones; i++) {
        const hv_zone_cfg_t *z = &c->cfg.zone[i];
        if (c->rt[i].state == HV_Z_DOSING && !hv_zone_blocked(c, s, i)) {
            c->out[z->pump_out] = true;
            if (z->valve_out >= 0) {
                c->out[z->valve_out] = true;
            }
        }
    }
}

void hv_step(hv_ctrl_t *c, const hv_snapshot_t *s)
{
    if (s->leak_fitted && s->leak == HV_YES && !c->p.leak_latched) {
        c->p.leak_latched = true;
        for (int i = 0; i < c->cfg.nzones; i++) {
            lock_zone(c, s, i, HV_LOCK_LEAK);
        }
    }
    if (s->stop_button && !c->p.stopped) {
        c->p.stopped = true;
        emit(c, HV_EV_STOP, -1, HV_STOP_BY_BUTTON, 0, 0);
    }
    if (s->day != c->p.day) {
        reset_day(c, s->day);
    }

    for (int i = 0; i < c->cfg.nzones; i++) {
        hv_zone_rt_t *z = &c->rt[i];
        switch (z->state) {
        case HV_Z_DOSING:
            if (hv_zone_blocked(c, s, i) || (!c->cfg.zone[i].enabled && !z->manual)) {
                end_dose(c, s, i, true);
            } else if (s->now_s >= z->until_s) {
                end_dose(c, s, i, false);
            }
            break;
        case HV_Z_SOAKING:
            /* Past the soak, wait for readings from after the dose. The wait
             * is bounded: a reading older than HV_READING_MAX_AGE_S counts as
             * missing, and a zone with no working reading isn't judged. */
            if (s->now_s >= z->until_s && readings_since_dose(c, s, i)) {
                finish_soak(c, s, i);
            }
            break;
        case HV_Z_IDLE:
        case HV_Z_OFF:
            z->state = c->cfg.zone[i].enabled ? HV_Z_IDLE : HV_Z_OFF;
            break;
        case HV_Z_LOCKED:
            break;
        }
    }

    /* Start what the pumps and the supply have room for, taking turns. */
    for (int k = 0; k < c->cfg.nzones; k++) {
        int i = (c->next_zone + k) % c->cfg.nzones;
        if (wants_auto_dose(c, s, i) && room_for(c, i)) {
            start_dose(c, s, i, c->cfg.zone[i].dose_s, false);
        }
    }

    drive_outputs(c, s);
}

hv_reason_t hv_cmd_water_now(hv_ctrl_t *c, const hv_snapshot_t *s, int zone, int seconds)
{
    if (zone < 0 || zone >= c->cfg.nzones || seconds < HV_DOSE_S_MIN) {
        return HV_R_BAD_ARGS;
    }
    if (seconds > HV_DOSE_S_MAX) {
        return HV_R_OVER_LIMIT;
    }
    if (c->p.leak_latched || leak_now(s)) {
        return HV_R_LEAK;
    }
    if (c->p.stopped) {
        return HV_R_STOPPED;
    }
    if (s->res_low[c->cfg.zone[zone].reservoir] != HV_NO) {
        return HV_R_RESERVOIR_LOW;
    }
    if (c->rt[zone].state == HV_Z_LOCKED) {
        return HV_R_LOCKED;
    }
    if (c->rt[zone].state == HV_Z_DOSING || !room_for(c, zone)) {
        return HV_R_BUSY;
    }
    if (!caps_allow(c, zone, seconds)) {
        return HV_R_DAILY_CAP;
    }
    start_dose(c, s, zone, seconds, true);
    drive_outputs(c, s);
    return HV_OK;
}

static void clear_one(hv_ctrl_t *c, int i)
{
    if (c->p.lock[i] == HV_LOCK_NONE) {
        return;
    }
    c->p.lock[i] = HV_LOCK_NONE;
    c->p.no_rise_count[i] = 0;
    c->rt[i].state = c->cfg.zone[i].enabled ? HV_Z_IDLE : HV_Z_OFF;
    emit(c, HV_EV_LOCK_CLEARED, i, 0, 0, 0);
}

hv_reason_t hv_cmd_clear_lock(hv_ctrl_t *c, const hv_snapshot_t *s, int zone)
{
    if (zone < -1 || zone >= c->cfg.nzones) {
        return HV_R_BAD_ARGS;
    }
    bool leak_locks = false;
    for (int i = 0; i < c->cfg.nzones; i++) {
        if ((zone == -1 || zone == i) && c->p.lock[i] == HV_LOCK_LEAK) {
            leak_locks = true;
        }
    }
    if (leak_locks && leak_now(s)) {
        return HV_R_LEAK;   /* still wet (or unreadable): the leak lock stays */
    }
    for (int i = 0; i < c->cfg.nzones; i++) {
        if (zone == -1 || zone == i) {
            clear_one(c, i);
        }
    }
    bool any_leak_lock = false;
    for (int i = 0; i < c->cfg.nzones; i++) {
        any_leak_lock |= c->p.lock[i] == HV_LOCK_LEAK;
    }
    if (!any_leak_lock && !leak_now(s)) {
        c->p.leak_latched = false;
    }
    return HV_OK;
}

static void stop_all(hv_ctrl_t *c, const hv_snapshot_t *s, int by)
{
    if (!c->p.stopped) {
        c->p.stopped = true;
        emit(c, HV_EV_STOP, -1, by, 0, 0);
    }
    for (int i = 0; i < c->cfg.nzones; i++) {
        if (c->rt[i].state == HV_Z_DOSING) {
            end_dose(c, s, i, true);   /* now, not at the next step */
        }
    }
    memset(c->out, 0, sizeof c->out);
}

hv_reason_t hv_cmd_stop(hv_ctrl_t *c, const hv_snapshot_t *s)
{
    stop_all(c, s, HV_STOP_BY_COMMAND);
    return HV_OK;
}

void hv_fault_stop(hv_ctrl_t *c, const hv_snapshot_t *s)
{
    stop_all(c, s, HV_STOP_BY_OUTPUT_FAULT);
}

hv_reason_t hv_cmd_resume(hv_ctrl_t *c)
{
    if (c->p.stopped) {
        c->p.stopped = false;
        emit(c, HV_EV_RESUME, -1, 0, 0, 0);
    }
    return HV_OK;
}

static bool in_range(int32_t v, int32_t lo, int32_t hi)
{
    return v >= lo && v <= hi;
}

/* Only watering settings change over MQTT. Which reservoir, pump, valve and
 * sensors a zone uses is wiring, set at the bench, so no command can send
 * tap water to a zone set up for RODI. */
hv_reason_t hv_cmd_set(hv_ctrl_t *c, int zone, const char *key, int32_t v)
{
    if (zone < 0 || zone >= c->cfg.nzones || key == NULL) {
        return HV_R_BAD_ARGS;
    }
    hv_zone_cfg_t *z = &c->cfg.zone[zone];
    if (strcmp(key, "on") == 0) {
        if (!in_range(v, 0, 1)) return HV_R_BAD_ARGS;
        hv_board_cfg_t trial = c->cfg;
        trial.zone[zone].enabled = v;
        hv_cfg_sanitize(&trial);
        if (v && !trial.zone[zone].enabled) return HV_R_BAD_ARGS;   /* its wiring can't work */
        z->enabled = v;
    } else if (strcmp(key, "water_below_pct") == 0) {
        if (!in_range(v, 0, 100)) return HV_R_OVER_LIMIT;
        z->water_below_pct = (uint8_t)v;
    } else if (strcmp(key, "dose_s") == 0) {
        if (!in_range(v, HV_DOSE_S_MIN, HV_DOSE_S_MAX)) return HV_R_OVER_LIMIT;
        z->dose_s = (uint16_t)v;
    } else if (strcmp(key, "soak_s") == 0) {
        if (!in_range(v, HV_SOAK_S_MIN, HV_SOAK_S_MAX)) return HV_R_OVER_LIMIT;
        z->soak_s = (uint32_t)v;
    } else if (strcmp(key, "hour_from") == 0) {
        if (!in_range(v, 0, 23)) return HV_R_OVER_LIMIT;
        z->hour_from = (int8_t)v;
    } else if (strcmp(key, "hour_to") == 0) {
        if (!in_range(v, 0, 23)) return HV_R_OVER_LIMIT;
        z->hour_to = (int8_t)v;
    } else if (strcmp(key, "max_doses_day") == 0) {
        if (!in_range(v, 1, HV_DOSES_DAY_MAX)) return HV_R_OVER_LIMIT;
        z->max_doses_day = (uint8_t)v;
    } else if (strcmp(key, "no_rise_limit") == 0) {
        if (!in_range(v, 1, HV_NO_RISE_LIMIT_MAX)) return HV_R_OVER_LIMIT;
        z->no_rise_limit = (uint8_t)v;
    } else if (strcmp(key, "min_rise_pct") == 0) {
        if (!in_range(v, 1, HV_MIN_RISE_PCT_MAX)) return HV_R_OVER_LIMIT;
        z->min_rise_pct = (uint8_t)v;
    } else {
        return HV_R_BAD_ARGS;
    }
    return HV_OK;
}

hv_reason_t hv_cmd_set_name(hv_ctrl_t *c, int zone, const char *name)
{
    if (zone < 0 || zone >= c->cfg.nzones || name == NULL || name[0] == '\0' || strlen(name) >= HV_NAME_LEN) {
        return HV_R_BAD_ARGS;
    }
    for (const char *p = name; *p; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '"' || *p == '\\') {
            return HV_R_BAD_ARGS;
        }
    }
    strcpy(c->cfg.zone[zone].name, name);
    return HV_OK;
}

hv_reason_t hv_cmd_set_cal(hv_ctrl_t *c, int sensor, int32_t cal_dry, int32_t cal_wet)
{
    if (sensor < 0 || sensor >= c->cfg.nsensors) {
        return HV_R_BAD_ARGS;
    }
    const hv_sensor_cfg_t *sc = &c->cfg.sensor[sensor];
    if (!in_range(cal_dry, sc->valid_min, sc->valid_max) || !in_range(cal_wet, sc->valid_min, sc->valid_max) ||
        llabs((int64_t)cal_dry - cal_wet) < HV_CAL_SPAN_MIN) {
        return HV_R_OVER_LIMIT;
    }
    c->cfg.sensor[sensor].cal_dry = cal_dry;
    c->cfg.sensor[sensor].cal_wet = cal_wet;
    return HV_OK;
}

const char *hv_reason_str(hv_reason_t r)
{
    switch (r) {
    case HV_OK: return "ok";
    case HV_R_UNKNOWN_CMD: return "unknown_cmd";
    case HV_R_BAD_ARGS: return "bad_args";
    case HV_R_OVER_LIMIT: return "over_limit";
    case HV_R_BUSY: return "busy";
    case HV_R_LOCKED: return "locked";
    case HV_R_RESERVOIR_LOW: return "reservoir_low";
    case HV_R_LEAK: return "leak";
    case HV_R_STOPPED: return "stopped";
    case HV_R_DAILY_CAP: return "daily_cap";
    }
    return "unknown_cmd";
}
