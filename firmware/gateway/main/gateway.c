/* Harvest sensor gateway: battery sensor nodes in by ESP-NOW, their
 * readings out to Ark by MQTT. It never waters and takes no commands; every
 * decision about the readings is in components/harvest_gateway (tested on
 * the PC), and this file only connects it to the chip: flash, Wi-Fi,
 * ESP-NOW, MQTT and the USB serial console.
 *
 * Topics (contract/README.md): harvest/<board>/readings, retained, at once
 * on every report taken and every 30 s between; harvest/<board>/avail,
 * retained, "offline" as the last will.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_console.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gw.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"

#define GW_FW_VERSION "0.1.0"

static const char *TAG = "gateway";

typedef struct {
    uint8_t mac[6];
    uint8_t len;
    uint8_t data[HV_LINK_MAX_LEN];
} radio_msg_t;

static QueueHandle_t s_radio_q;
static gw_wiring_t s_wiring;
static hv_nodes_t s_nodes;
static char s_buf[12288];
static char s_last[12288];
static SemaphoreHandle_t s_last_lock;
static esp_mqtt_client_handle_t s_mqtt;
static volatile bool s_mqtt_up;
static char s_topic_readings[48], s_topic_avail[48];

/* ---- flash: the wiring, kept as the JSON it was set from ---- */

static bool wiring_load(gw_wiring_t *w)
{
    nvs_handle_t h;
    if (nvs_open("harvest", NVS_READONLY, &h) != ESP_OK) return false;
    char *text = malloc(GW_WIRING_MAX);
    size_t len = GW_WIRING_MAX;
    bool ok = text && nvs_get_blob(h, "gw_wiring", text, &len) == ESP_OK;
    nvs_close(h);
    char note[160];
    gw_wiring_t empty = {0};
    if (ok && !gw_wiring_apply(&empty, text, len, note, sizeof note)) {
        ESP_LOGE(TAG, "stored wiring not usable: %s", note);
        ok = false;
    }
    if (ok) *w = empty;
    free(text);
    return ok;
}

static bool wiring_save(const char *text, size_t len)
{
    nvs_handle_t h;
    if (nvs_open("harvest", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, "gw_wiring", text, len) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

/* ---- radio: Wi-Fi station for MQTT, ESP-NOW for the nodes ---- */

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect();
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
    xQueueSend(s_radio_q, &m, 0);
}

static void radio_init(void)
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
    for (int i = 0; i < s_wiring.nnodes; i++) {
        esp_now_peer_info_t peer = {.channel = 0, .ifidx = WIFI_IF_STA, .encrypt = true};
        memcpy(peer.peer_addr, s_wiring.node[i].mac, 6);
        memcpy(peer.lmk, s_wiring.key[i], ESP_NOW_KEY_LEN);
        if (esp_now_add_peer(&peer) != ESP_OK) ESP_LOGE(TAG, "node %d couldn't be paired", i + 1);
    }
}

/* ---- MQTT ---- */

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (id == MQTT_EVENT_CONNECTED) {
        s_mqtt_up = true;
        esp_mqtt_client_publish(s_mqtt, s_topic_avail, "online", 0, 1, 1);
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        s_mqtt_up = false;
    }
}

static void net_init(void)
{
    snprintf(s_topic_readings, sizeof s_topic_readings, "harvest/%s/readings", s_wiring.board);
    snprintf(s_topic_avail, sizeof s_topic_avail, "harvest/%s/avail", s_wiring.board);
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = CONFIG_HARVEST_MQTT_URI,
        .credentials.username = CONFIG_HARVEST_MQTT_USER,
        .credentials.authentication.password = CONFIG_HARVEST_MQTT_PASSWORD,
        .session.last_will = {.topic = s_topic_avail, .msg = "offline", .qos = 1, .retain = 1},
        .session.keepalive = 30,
    };
    if (strncmp(CONFIG_HARVEST_MQTT_URI, "mqtts://", 8) == 0 || strncmp(CONFIG_HARVEST_MQTT_URI, "wss://", 6) == 0) {
        cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }
    s_mqtt = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, on_mqtt, NULL);
    esp_mqtt_client_start(s_mqtt);
}

/* ---- console ---- */

static int cmd_wiring(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static char buf[GW_WIRING_MAX];
    int n = gw_wiring_json(&s_wiring, false, buf, sizeof buf);
    printf("%s\n", s_wiring.board[0] && n > 0 ? buf : "(no wiring set)");
    return 0;
}

static int cmd_wiring_set(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static char line[GW_WIRING_MAX + 2];
    static gw_wiring_t w;
    char note[160];
    printf("Paste the gateway wiring JSON on one line:\n");
    if (!fgets(line, sizeof line, stdin)) return 1;
    size_t n = strcspn(line, "\r\n");
    w = s_wiring;   /* keys left out are kept for nodes already paired */
    if (!gw_wiring_apply(&w, line, n, note, sizeof note)) {
        printf("Not changed: %s\n", note);
        return 1;
    }
    /* Stored with every key, including those kept from before, so the
     * gateway can pair every node again after a restart. */
    int len = gw_wiring_json(&w, true, line, sizeof line);
    if (len < 0 || !wiring_save(line, (size_t)len)) {
        printf("Not changed: couldn't save to flash\n");
        return 1;
    }
    printf("Saved. Restarting with the new wiring.\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    xSemaphoreTake(s_last_lock, portMAX_DELAY);
    printf("%s\n", s_last[0] ? s_last : "(nothing yet)");
    xSemaphoreGive(s_last_lock);
    return 0;
}

static void console_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "gateway>";
    rc.max_cmdline_length = 256;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    if (esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl) != ESP_OK) return;
    const esp_console_cmd_t cmds[] = {
        {.command = "wiring", .help = "Print the gateway wiring (no keys)", .func = cmd_wiring},
        {.command = "wiring-set", .help = "Set the gateway wiring from one line of JSON, then restart", .func = cmd_wiring_set},
        {.command = "status", .help = "Print the last readings message", .func = cmd_status},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) esp_console_cmd_register(&cmds[i]);
    esp_console_register_help_command();
    esp_console_start_repl(repl);
}

/* ---- the loop ---- */

static void led(bool on)
{
#if CONFIG_HARVEST_LED_GPIO >= 0
    gpio_set_level(CONFIG_HARVEST_LED_GPIO, on);
#else
    (void)on;
#endif
}

static void gateway_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);
    uint32_t last_pub = 0, tick = 0;
    bool published = false;
    for (;;) {
        uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000);
        bool taken = false;
        radio_msg_t m;
        while (xQueueReceive(s_radio_q, &m, 0) == pdTRUE) {
            hv_node_rx_t r = hv_nodes_rx(&s_nodes, m.mac, m.data, m.len, now_s);
            taken |= r == HV_NODE_RX_TAKEN;
            if (r == HV_NODE_RX_BAD) ESP_LOGW(TAG, "a node's report didn't decode or has the wrong probe count");
        }
        if (gw_publish_due(taken, now_s, last_pub, published)) {
            int n = gw_readings_json(&s_wiring, &s_nodes, now_s, now_s, GW_FW_VERSION, s_buf, sizeof s_buf);
            if (n > 0) {
                if (s_mqtt_up) esp_mqtt_client_publish(s_mqtt, s_topic_readings, s_buf, n, 0, 1);
                xSemaphoreTake(s_last_lock, portMAX_DELAY);
                memcpy(s_last, s_buf, (size_t)n + 1);
                xSemaphoreGive(s_last_lock);
            }
            last_pub = now_s;
            published = true;
        }
        led(s_mqtt_up ? (tick / 10) % 2 : true);   /* blinking = connected */
        tick++;
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
#if CONFIG_HARVEST_LED_GPIO >= 0   /* a preprocessor test: with no LED, -1 isn't a shift count */
    gpio_config_t c = {.pin_bit_mask = 1ULL << CONFIG_HARVEST_LED_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&c);
#endif
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "flash storage reset: the wiring is gone");
        nvs_flash_erase();
        nvs_flash_init();
    }
    s_last_lock = xSemaphoreCreateMutex();
    s_radio_q = xQueueCreate(32, sizeof(radio_msg_t));
    bool wired = wiring_load(&s_wiring);
    gw_nodes(&s_wiring, &s_nodes);
    hv_nodes_init(&s_nodes);
    radio_init();
    if (wired) {
        net_init();
        xTaskCreate(gateway_task, "gateway", 8192, NULL, 5, NULL);
    } else {
        ESP_LOGW(TAG, "no wiring stored: set it with wiring-set on this console");
    }
    console_init();
}
