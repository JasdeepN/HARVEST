/* Wi-Fi station (for MQTT) and ESP-NOW (for the battery sensor nodes). The
 * nodes follow the channel of the router the board is joined to. */
#include <string.h>

#include "app.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"

static const char *TAG = "radio";

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();   /* keep trying; watering doesn't wait for Wi-Fi */
    }
}

/* Runs in the Wi-Fi task: copy and queue, never block. */
static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || len <= 0 || len > HV_LINK_MAX_LEN) return;
    radio_msg_t m;
    memcpy(m.mac, info->src_addr, 6);
    m.len = (uint8_t)len;
    memcpy(m.data, data, (size_t)len);
    xQueueSend(g_radio_q, &m, 0);
}

void radio_init(const hv_wiring_t *w)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    wifi_config_t sta = {0};
    strncpy((char *)sta.sta.ssid, CONFIG_HARVEST_WIFI_SSID, sizeof sta.sta.ssid);
    strncpy((char *)sta.sta.password, CONFIG_HARVEST_WIFI_PASSWORD, sizeof sta.sta.password);
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    /* No modem sleep: a sleeping radio misses ESP-NOW reports. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (strlen(CONFIG_HARVEST_ESPNOW_PMK) != 16 || strcmp(CONFIG_HARVEST_ESPNOW_PMK, "CHANGE_ME_PMK_16") == 0) {
        ESP_LOGE(TAG, "ESP-NOW key not set (idf.py menuconfig): sensor nodes won't be heard");
        return;
    }
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_set_pmk((const uint8_t *)CONFIG_HARVEST_ESPNOW_PMK));
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));
    for (int i = 0; i < w->nnodes; i++) {
        if (!w->node[i].enabled) continue;
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA, .encrypt = true};
        memcpy(peer.peer_addr, w->node[i].mac, 6);
        memcpy(peer.lmk, w->node_key[i], ESP_NOW_KEY_LEN);
        if (esp_now_add_peer(&peer) != ESP_OK) ESP_LOGE(TAG, "node %d couldn't be paired", i + 1);
    }
}
