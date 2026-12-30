/* The smart plugs: one task sends each plug the state the climate wants
 * and reads it back, over plain HTTP on the board's own access point. The
 * plugs get their addresses from the board's DHCP server; each is found by
 * its MAC. A plug with a password set on it isn't supported: leave the
 * plug's own login off (the network itself is WPA2 and only the plugs are
 * on it). The control task never waits for a plug. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

static const char *TAG = "plugs";

hv_plug_rt_t g_plugs[HV_PLUGS_MAX];
SemaphoreHandle_t g_plugs_lock;
static hv_plug_cfg_t s_cfg[HV_PLUGS_MAX];
static int s_n;

typedef struct { char buf[768]; int len; } body_t;

static esp_err_t on_http(esp_http_client_event_t *e)
{
    body_t *b = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && b && e->data_len > 0) {
        int room = (int)sizeof b->buf - 1 - b->len;
        int n = e->data_len < room ? e->data_len : room;
        if (n > 0) {
            memcpy(b->buf + b->len, e->data, (size_t)n);
            b->len += n;
        }
    }
    return ESP_OK;
}

/* GET http://ip/path; true with the body when the plug answered 200. */
static bool get(const char *ip, const char *path, body_t *b)
{
    char url[128];
    snprintf(url, sizeof url, "http://%s%s", ip, path);
    b->len = 0;
    esp_http_client_config_t c = {.url = url, .timeout_ms = 1500, .event_handler = on_http, .user_data = b,
                                  .disable_auto_redirect = true};
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return false;
    bool ok = esp_http_client_perform(h) == ESP_OK && esp_http_client_get_status_code(h) == 200;
    esp_http_client_cleanup(h);
    b->buf[b->len] = '\0';
    return ok && b->len > 0 && b->buf[0] == '{';
}

static bool ip_of(const uint8_t mac[6], char *ip, size_t len)
{
    esp_netif_t *ap = radio_ap_netif();
    if (!ap) return false;
    esp_netif_pair_mac_ip_t pair = {0};
    memcpy(pair.mac, mac, 6);
    if (esp_netif_dhcps_get_clients_by_mac(ap, 1, &pair) != ESP_OK || pair.ip.addr == 0) return false;
    snprintf(ip, len, IPSTR, IP2STR(&pair.ip));
    return true;
}

static void plug_task(void *arg)
{
    (void)arg;
    static body_t body;
    for (;;) {
        for (int i = 0; i < s_n; i++) {
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
            hv_plug_rt_t p;
            xSemaphoreTake(g_plugs_lock, portMAX_DELAY);
            p = g_plugs[i];
            xSemaphoreGive(g_plugs_lock);
            if (!hv_plug_due(&p, now)) continue;

            char ip[16], path[96];
            bool have_ip = ip_of(s_cfg[i].mac, ip, sizeof ip);
            bool sent = have_ip && hv_plug_set_path(&s_cfg[i], &p, path, sizeof path) > 0 && get(ip, path, &body);
            hv_plug_sent(&p, now, sent);
            bool read = sent && hv_plug_status_path(&s_cfg[i], path, sizeof path) > 0 && get(ip, path, &body) &&
                        hv_plug_status(&p, body.buf, (size_t)body.len);
            if (!sent && p.fails == HV_PLUG_UNREACHABLE_FAILS) {
                ESP_LOGW(TAG, "%s isn't answering%s", s_cfg[i].name, have_ip ? "" : " (not on the plug network)");
            }
            /* Keep what the control task wants now; take the rest from this
             * round. If it changed meanwhile, acked_on (what was sent)
             * differs from want and the plug is due again at once. */
            xSemaphoreTake(g_plugs_lock, portMAX_DELAY);
            bool want = g_plugs[i].want, wd = g_plugs[i].watchdog;
            if (!read) {
                p.reported = g_plugs[i].reported;
                p.output = g_plugs[i].output;
                p.watts = g_plugs[i].watts;
            }
            g_plugs[i] = p;
            g_plugs[i].want = want;
            g_plugs[i].watchdog = wd;
            xSemaphoreGive(g_plugs_lock);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void plugs_start(const hv_wiring_t *w)
{
    g_plugs_lock = xSemaphoreCreateMutex();
    for (int i = 0; i < HV_PLUGS_MAX; i++) hv_plug_init(&g_plugs[i]);
    s_n = w->nplugs;
    memcpy(s_cfg, w->plug, sizeof s_cfg);
    if (s_n > 0 && radio_ap_netif()) xTaskCreate(plug_task, "plugs", 6144, NULL, 4, NULL);
}
