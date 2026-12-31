/* Harvest garden controller: one control task owns the watering logic.
 *
 * Every 50 ms it reads the floats, leak sensor and stop button. Every second
 * it takes in sensor node reports and commands, runs the watering logic,
 * drives the outputs and checks them, publishes events, and saves to flash
 * whatever changed. Every 5 s it reads the air and publishes the status.
 * Watering never waits for Wi-Fi, MQTT or Ark.
 *
 * The same task runs each grow area's climate once a second after the
 * watering: it switches the areas' devices on the board's own channels at
 * once and hands the plug task what each smart plug should be, and
 * publishes the climate report every 5 s and whenever a device changes.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hv_climjson.h"
#include "hv_cmd.h"
#include "hv_io.h"
#include "hv_json.h"
#include "hv_nodes.h"
#include "nvs_flash.h"

static const char *TAG = "harvest";

QueueHandle_t g_radio_q, g_cmd_q;

static hv_wiring_t s_wiring;
static hv_ctrl_t s_ctrl;
static hv_snapshot_t s_snap;
static hv_nodes_t s_nodes;
static hv_outbus_t s_outbus;
static hv_air_t s_air = {NAN, NAN, NAN};
static char s_buf[32768];
static hv_climate_t s_clim;
static hv_clim_snap_t s_csnap;
/* The two air sensors' last good readings. */
typedef struct { bool ever; float temp_c, rh_pct; uint32_t at_s; } air_src_t;
static air_src_t s_src[HV_AIR_SOURCES];

static const char *reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "other";
    }
}

/* Local day and hour from the time zone rules. Before SNTP has set the
 * clock, the day stays the stored one and the hour is unknown. */
static void local_day_hour(int32_t stored_day, int32_t *day, int8_t *hour)
{
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    int64_t local = (int64_t)hv_days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) * 86400 +
                    lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
    hv_clock((int64_t)now, (int32_t)(local - (int64_t)now), stored_day, day, hour);
}

/* Local minute of the day, or -1 before the clock is set. */
static int16_t local_minute(void)
{
    time_t now = time(NULL);
    if ((int64_t)now < HV_CLOCK_VALID_AFTER) return -1;
    struct tm lt;
    localtime_r(&now, &lt);
    return (int16_t)(lt.tm_hour * 60 + lt.tm_min);
}

static void air_src_update(int i, float t, float rh, uint32_t now)
{
    if (isnan(t) || isnan(rh)) return;
    s_src[i] = (air_src_t){true, t, rh, now};
}

/* The climate's inputs: each area's own air sensor, the clock, and the
 * watering's stop and leak. */
static void read_climate_snapshot(void)
{
    s_csnap.now_s = s_snap.now_s;
    s_csnap.minute = local_minute();
    for (int a = 0; a < s_clim.cfg.nareas; a++) {
        int src = s_wiring.area_air[a] - 1;
        const air_src_t *r = src >= 0 && src < HV_AIR_SOURCES ? &s_src[src] : NULL;
        if (!r || !r->ever) {
            s_csnap.air[a] = (hv_air_reading_t){.ok = false};
            continue;
        }
        s_csnap.air[a] = (hv_air_reading_t){.ok = true, .temp_c10 = (int16_t)lroundf(r->temp_c * 10),
                                            .rh_x10 = (int16_t)lroundf(r->rh_pct * 10), .co2_x10 = -1,
                                            .age_s = s_snap.now_s - r->at_s};
        /* The SCD41 sits with the first SHT45, so only that area has CO2. */
        if (src == 0 && !isnan(s_air.co2_ppm)) s_csnap.air[a].co2_x10 = lroundf(s_air.co2_ppm * 10);
    }
    /* What rules may read besides the air: each zone's moisture and each
     * outlet's plug power. */
    for (int z = 0; z < HV_ZONES_MAX; z++) {
        s_csnap.moisture[z] = (int8_t)(z < s_ctrl.cfg.nzones ? hv_zone_pct(&s_ctrl, &s_snap, z) : -1);
    }
    for (int i = 0; i < HV_OUTLETS_MAX; i++) s_csnap.watts[i] = NAN;
    if (g_plugs_lock) {
        xSemaphoreTake(g_plugs_lock, portMAX_DELAY);
        for (int i = 0; i < s_clim.cfg.noutlets; i++) {
            const hv_act_t *act = &s_wiring.outlet_act[i];
            if (act->kind == HV_ACT_PLUG && act->idx < HV_PLUGS_MAX && g_plugs[act->idx].reported) {
                s_csnap.watts[i] = g_plugs[act->idx].watts;
            }
        }
        xSemaphoreGive(g_plugs_lock);
    }
    s_csnap.stopped = s_ctrl.p.stopped;
    s_csnap.leak = s_ctrl.p.leak_latched || (s_snap.leak_fitted && s_snap.leak == HV_YES);
}

/* Outlets on the board's own channels go into the outputs with the pumps;
 * plugs go to the plug task. Returns true if any outlet changed. */
static bool drive_climate(void)
{
    static bool last[HV_OUTLETS_MAX];
    static uint8_t last_alarms[HV_OUTLETS_MAX];
    bool changed = false;
    for (int i = 0; i < s_clim.cfg.noutlets; i++) {
        bool on = hv_outlet_want(&s_clim, i);
        changed |= on != last[i];
        last[i] = on;
        const hv_act_t *act = &s_wiring.outlet_act[i];
        float watts = NAN;
        if (act->kind == HV_ACT_OUT && act->idx < HV_OUTPUTS_MAX) {
            s_ctrl.out[act->idx] = on;
        } else if (act->kind == HV_ACT_PLUG && act->idx < HV_PLUGS_MAX && g_plugs_lock) {
            xSemaphoreTake(g_plugs_lock, portMAX_DELAY);
            hv_plug_want(&g_plugs[act->idx], on, hv_role_needs_watchdog(s_clim.cfg.outlet[i].role));
            if (g_plugs[act->idx].reported) watts = g_plugs[act->idx].watts;
            xSemaphoreGive(g_plugs_lock);
        }
        /* A new alarm goes out at once, not at the next 5 s report. */
        uint8_t alarms = hv_outlet_alarms(&s_clim, i, watts, s_csnap.now_s);
        changed |= alarms != last_alarms[i];
        last_alarms[i] = alarms;
    }
    return changed;
}

static void publish_climate(void)
{
    static hv_plug_rt_t plugs[HV_PLUGS_MAX];
    if (g_plugs_lock) {
        xSemaphoreTake(g_plugs_lock, portMAX_DELAY);
        memcpy(plugs, g_plugs, sizeof plugs);
        xSemaphoreGive(g_plugs_lock);
    }
    int n = hv_climate_json(&s_clim, &s_wiring, plugs, &s_csnap, s_buf, sizeof s_buf);
    if (n > 0) net_publish_climate(s_buf, n);
}

static void publish_status(void)
{
    int n = hv_status_json(&s_ctrl, &s_snap, &s_nodes, &s_air, s_wiring.board, (uint32_t)(esp_timer_get_time() / 1000000),
                           HV_FW_VERSION, s_buf, sizeof s_buf);
    if (n > 0) {
        net_publish_status(s_buf, n);
        memcpy(g_last_status, s_buf, (size_t)n + 1);
    }
}

static bool publish_events(void)
{
    char e[160];
    bool any = s_ctrl.nevents > 0;
    for (int i = 0; i < s_ctrl.nevents; i++) {
        int n = hv_event_json(&s_ctrl.events[i], e, sizeof e);
        net_publish_event(e, n);
    }
    if (s_ctrl.events_dropped) ESP_LOGW(TAG, "events dropped: more than %d in one step", HV_EVENTS_MAX);
    s_ctrl.nevents = 0;
    s_ctrl.events_dropped = false;
    return any;
}

static void read_snapshot(void)
{
    s_snap.now_s = (uint32_t)(esp_timer_get_time() / 1000000);
    local_day_hour(s_ctrl.p.day, &s_snap.day, &s_snap.hour);
    for (int k = 0; k < HV_SENSORS_MAX; k++) {
        /* Only node probes on this board for now: a slot no node fills reads
         * as failed, so its zone won't water. */
        s_snap.sensor[k] = (hv_reading_t){.ok = false, .temp_c10 = HV_TEMP_UNKNOWN};
    }
    hv_nodes_fill(&s_nodes, s_snap.now_s, &s_snap);
    for (int r = 0; r < HV_RESERVOIRS_MAX; r++) s_snap.res_low[r] = board_float(r);
    s_snap.leak = board_leak(&s_snap.leak_fitted);
    s_snap.stop_button = board_stop_pressed();
}

static void drive_outputs(void)
{
    if (s_outbus.in_reset) {
        if (s_ctrl.p.stopped) return;   /* held off until someone resumes */
        hv_outbus_release(&s_outbus);
        board_expanders_reset(false);
    }
    bool any_on = false;
    for (int i = 0; i < HV_OUTPUTS_MAX; i++) any_on |= s_ctrl.out[i];
    bool read_ok;
    bool wrote = board_outputs_write(s_ctrl.out, &read_ok);
    if (hv_outbus_after(&s_outbus, wrote, read_ok, any_on) == HV_OUTBUS_RESET) {
        ESP_LOGE(TAG, "outputs can't be driven or checked: expanders held in reset, everything stopped");
        board_expanders_reset(true);
        hv_fault_stop(&s_ctrl, &s_snap);
    }
}

static void control_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    hv_persist_t saved = s_ctrl.p;
    hv_board_cfg_t saved_cfg = s_ctrl.cfg;
    hv_climate_cfg_t saved_clim = s_clim.cfg;
    bool force_climate = true;
    int64_t last_persist_save = 0;
    uint32_t tick = 0;
    bool force_status = true;
    uint32_t last_inputs = 0;
    for (;;) {
        board_inputs_poll();
        /* The safety inputs are acted on at once, not at the next second: a
         * change to any of them runs the step now. */
        bool fitted;
        uint32_t inputs = (uint32_t)board_leak(&fitted) | (uint32_t)board_stop_pressed() << 2;
        for (int r = 0; r < HV_RESERVOIRS_MAX; r++) inputs |= (uint32_t)board_float(r) << (4 + 2 * r);
        bool inputs_changed = inputs != last_inputs;
        last_inputs = inputs;
        if (tick % 20 == 0 || inputs_changed) {   /* once a second, or now */
            radio_msg_t m;
            while (xQueueReceive(g_radio_q, &m, 0) == pdTRUE) {
                hv_nodes_rx(&s_nodes, m.mac, m.data, m.len, (uint32_t)(esp_timer_get_time() / 1000000));
            }
            read_snapshot();
            cmd_msg_t c;
            while (xQueueReceive(g_cmd_q, &c, 0) == pdTRUE) {
                char reply[160];
                hv_cmd_result_t r = hv_cmd_handle(&s_ctrl, &s_clim, &s_snap, c.text, c.len, reply, sizeof reply);
                if (r.reply) net_publish_reply(reply, (int)strlen(reply));
                force_status = true;
                force_climate |= r.clim_changed;
            }
            hv_step(&s_ctrl, &s_snap);
            read_climate_snapshot();
            hv_climate_step(&s_clim, &s_csnap);
            force_climate |= drive_climate();
            drive_outputs();
            force_status |= publish_events();

            /* Settings changed by a command: keep them with the wiring. */
            if (memcmp(&saved_cfg, &s_ctrl.cfg, sizeof saved_cfg) != 0 ||
                memcmp(&saved_clim, &s_clim.cfg, sizeof saved_clim) != 0) {
                s_wiring.cfg = s_ctrl.cfg;
                s_wiring.clim = s_clim.cfg;
                if (store_save_wiring(&s_wiring)) {
                    saved_cfg = s_ctrl.cfg;
                    saved_clim = s_clim.cfg;
                }
            }
            /* Locks, stop and daily counts: saved when they change, at most
             * every 5 s, and at once for a lock, a leak or a stop. */
            int64_t now = esp_timer_get_time();
            if (memcmp(&saved, &s_ctrl.p, sizeof saved) != 0) {
                bool urgent = s_ctrl.p.stopped != saved.stopped || s_ctrl.p.leak_latched != saved.leak_latched ||
                              memcmp(saved.lock, s_ctrl.p.lock, sizeof saved.lock) != 0;
                if ((urgent || now - last_persist_save > 5000000) && store_save_persist(&s_ctrl.p)) {
                    saved = s_ctrl.p;
                    last_persist_save = now;
                }
            }
            if (tick % 100 == 0) {   /* every 5 s */
                uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000);
                air_read(&s_air.temp_c, &s_air.rh_pct, &s_air.co2_ppm);
                air_src_update(0, s_air.temp_c, s_air.rh_pct, now_s);
                float t2, rh2;
                air_read2(&t2, &rh2);
                air_src_update(1, t2, rh2, now_s);
                force_status = true;
                force_climate = true;
            }
            if (force_status) {
                publish_status();
                force_status = false;
            }
            if (force_climate && s_clim.cfg.nareas > 0) {
                publish_climate();
                force_climate = false;
            }
            board_led(net_connected() ? (tick / 20) % 2 : true);   /* blinking = connected */
        }
        esp_task_wdt_reset();
        tick++;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    /* Outputs first: held off before anything else can go wrong. */
    bool outputs = board_init();

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "flash storage reset: wiring, settings and locks are gone");
        nvs_flash_erase();
        nvs_flash_init();
    }
    if (!store_load_wiring(&s_wiring)) {
        memset(&s_wiring, 0, sizeof s_wiring);
        strcpy(s_wiring.board, "harvest-new");
        ESP_LOGW(TAG, "no wiring stored: nothing will water until it's set (wiring-set)");
    }
    hv_persist_t p;
    bool have_p = store_load_persist(&p);
    setenv("TZ", CONFIG_HARVEST_TZ, 1);
    tzset();
    int32_t day;
    int8_t hour;
    local_day_hour(have_p ? p.day : 0, &day, &hour);
    hv_init(&s_ctrl, &s_wiring.cfg, have_p ? &p : NULL, day);
    hv_climate_init(&s_clim, &s_wiring.clim, (uint32_t)(esp_timer_get_time() / 1000000));
    hv_wiring_nodes(&s_wiring, &s_nodes);
    hv_nodes_sanitize(&s_nodes, s_wiring.cfg.nsensors);
    hv_nodes_init(&s_nodes);
    if (!outputs) {
        hv_fault_stop(&s_ctrl, &s_snap);   /* no expander: say so rather than pretend to water */
        board_expanders_reset(true);
        s_outbus.in_reset = true;
    }

    g_radio_q = xQueueCreate(32, sizeof(radio_msg_t));
    g_cmd_q = xQueueCreate(4, sizeof(cmd_msg_t));
    air_init();
    radio_init(&s_wiring);
    plugs_start(&s_wiring);
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);
    net_init(s_wiring.board);
    console_init();

    xTaskCreate(control_task, "control", 8192, NULL, 5, NULL);

    /* The boot event, once MQTT is up (or not at all if it never comes). */
    char boot[96];
    int n = hv_boot_json(reset_reason(), HV_FW_VERSION, boot, sizeof boot);
    for (int i = 0; i < 600 && !net_connected(); i++) vTaskDelay(pdMS_TO_TICKS(100));
    net_publish_event(boot, n);
}
