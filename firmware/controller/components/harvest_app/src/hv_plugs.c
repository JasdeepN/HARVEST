#include "hv_plugs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "hv_jr.h"

void hv_plug_init(hv_plug_rt_t *p)
{
    memset(p, 0, sizeof *p);
    p->watts = NAN;
}

void hv_plug_want(hv_plug_rt_t *p, bool on, bool watchdog)
{
    p->want = on;
    p->watchdog = watchdog;
}

static uint32_t backoff_s(uint8_t fails)
{
    uint32_t s = fails ? 1u << (fails > 5 ? 5 : fails) : 0;
    return s > HV_PLUG_RETRY_MAX_S ? HV_PLUG_RETRY_MAX_S : s;
}

bool hv_plug_due(const hv_plug_rt_t *p, uint32_t now_s)
{
    if (now_s - p->last_try_s < backoff_s(p->fails)) return false;
    if (!p->acked || p->acked_on != p->want) return true;
    return now_s - p->last_ok_s >= HV_PLUG_REFRESH_S;
}

int hv_plug_set_path(const hv_plug_cfg_t *c, const hv_plug_rt_t *p, char *buf, size_t len)
{
    int n = p->want && p->watchdog
                ? snprintf(buf, len, "/rpc/Switch.Set?id=%u&on=true&toggle_after=%u", c->sw, HV_PLUG_WATCHDOG_S)
                : snprintf(buf, len, "/rpc/Switch.Set?id=%u&on=%s", c->sw, p->want ? "true" : "false");
    return n < 0 || (size_t)n >= len ? -1 : n;
}

int hv_plug_status_path(const hv_plug_cfg_t *c, char *buf, size_t len)
{
    int n = snprintf(buf, len, "/rpc/Switch.GetStatus?id=%u", c->sw);
    return n < 0 || (size_t)n >= len ? -1 : n;
}

void hv_plug_sent(hv_plug_rt_t *p, uint32_t now_s, bool ok)
{
    p->last_try_s = now_s;
    if (ok) {
        p->acked = true;
        p->acked_on = p->want;
        p->last_ok_s = now_s;
        p->fails = 0;
    } else {
        p->acked = false;   /* unknown now: resend as soon as the backoff allows */
        if (p->fails < 255) p->fails++;
    }
}

bool hv_plug_status(hv_plug_rt_t *p, const char *json, size_t len)
{
    hv_jr_tok_t t[64];
    if (hv_jr_parse(json, len, t, 64) < 1 || t[0].type != HV_JR_OBJ) return false;
    bool output;
    if (!hv_jr_bool(t, hv_jr_get(json, t, 0, "output"), &output)) return false;
    p->reported = true;
    p->output = output;
    p->watts = NAN;
    int w = hv_jr_get(json, t, 0, "apower");
    if (w >= 0 && t[w].type == HV_JR_NUM) {
        char num[24];
        size_t n = (size_t)t[w].len < sizeof num - 1 ? (size_t)t[w].len : sizeof num - 1;
        memcpy(num, json + t[w].start, n);
        num[n] = '\0';
        float v;
        if (sscanf(num, "%f", &v) == 1 && v >= 0 && v < 100000) p->watts = v;
    }
    /* Powered back up in its default state, switched by hand, or timed out:
     * put it right now rather than at the next refresh. */
    if (p->acked && p->output != p->acked_on) p->acked = false;
    return true;
}

bool hv_plug_reachable(const hv_plug_rt_t *p)
{
    return p->fails < HV_PLUG_UNREACHABLE_FAILS && (p->acked || p->reported);
}

bool hv_plug_disagrees(const hv_plug_rt_t *p)
{
    return hv_plug_reachable(p) && p->reported && p->output != p->want;
}

bool hv_role_needs_watchdog(int role)
{
    return role == HV_ROLE_HEATER || role == HV_ROLE_HUMIDIFIER;
}
