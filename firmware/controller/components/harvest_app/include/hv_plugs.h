/* Smart plugs (Shelly, Gen2 and later) switched by the board itself over its
 * own Wi-Fi network, so the climate doesn't depend on the house router, Ark
 * or Home Assistant. The plugs join the board's access point and get their
 * address from its DHCP server; the wiring names each plug by its MAC.
 *
 * The board sends each plug its state when it changes and again every
 * HV_PLUG_REFRESH_S, and reads it back (on or off, watts) to check it. A
 * plug that powers back up in another state is put right at the next read.
 *
 * Self-off timer: for a heater or a humidifier, every "on" goes with
 * toggle_after, so the plug turns itself off HV_PLUG_WATCHDOG_S after the
 * last refresh. If the board dies, hangs or loses its Wi-Fi with the heater
 * on, the heater goes off by itself. Check on the bench that a refresh
 * restarts the plug's timer (it should keep running while refreshed).
 *
 * This file is the plug bookkeeping only, no I/O, so it's tested on a PC;
 * main/plugs.c does the HTTP. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hv_climate.h"

#define HV_PLUGS_MAX              16
#define HV_PLUG_REFRESH_S         20
#define HV_PLUG_WATCHDOG_S        90   /* > 4 refreshes, so a lost request or two can't drop the heater */
#define HV_PLUG_UNREACHABLE_FAILS 3
#define HV_PLUG_RETRY_MAX_S       30

typedef struct {
    char    name[HV_NAME_LEN];
    uint8_t mac[6];
    uint8_t sw;                 /* the plug's switch id, 0 on a one-outlet plug */
} hv_plug_cfg_t;

/* Where an area's device is switched from. */
enum { HV_ACT_NONE = 0, HV_ACT_PLUG, HV_ACT_OUT };
typedef struct {
    uint8_t kind;               /* HV_ACT_* */
    uint8_t idx;                /* plug index, or the board's output channel */
} hv_act_t;

typedef struct {
    bool     want;
    bool     watchdog;          /* send "on" with the self-off timer */
    bool     acked;             /* the plug confirmed the state in acked_on */
    bool     acked_on;
    uint32_t last_ok_s;
    uint32_t last_try_s;
    uint8_t  fails;             /* requests in a row that got no answer */
    bool     reported;          /* a status read has come back */
    bool     output;            /* the plug's own report: on or off */
    float    watts;             /* NAN when the plug doesn't measure */
} hv_plug_rt_t;

/* Nothing confirmed yet: every plug is due at once. */
void hv_plug_init(hv_plug_rt_t *p);
/* Set what the climate wants; a change makes the plug due now. */
void hv_plug_want(hv_plug_rt_t *p, bool on, bool watchdog);
/* Time to send this plug its state? */
bool hv_plug_due(const hv_plug_rt_t *p, uint32_t now_s);
/* The request path for sending the state, e.g.
 * /rpc/Switch.Set?id=0&on=true&toggle_after=90. Returns length or -1. */
int hv_plug_set_path(const hv_plug_cfg_t *c, const hv_plug_rt_t *p, char *buf, size_t len);
int hv_plug_status_path(const hv_plug_cfg_t *c, char *buf, size_t len);
/* After a Switch.Set: ok = the plug answered 200 with a JSON body. */
void hv_plug_sent(hv_plug_rt_t *p, uint32_t now_s, bool ok);
/* A Switch.GetStatus answer, {"id":0,"output":true,"apower":12.5,...}.
 * Returns false (and changes nothing) if it can't be read. A plug found in
 * the wrong state is sent its state again at once. */
bool hv_plug_status(hv_plug_rt_t *p, const char *json, size_t len);
bool hv_plug_reachable(const hv_plug_rt_t *p);
/* Reachable, and its own report differs from what the board wants. */
bool hv_plug_disagrees(const hv_plug_rt_t *p);

/* Whether a device's plug gets the self-off timer: heaters and humidifiers. */
bool hv_dev_needs_watchdog(int dev);
