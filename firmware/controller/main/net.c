/* MQTT to Ark: status, events and replies out; commands in. Topics follow
 * contract/README.md: harvest/<board>/{status,event,cmd,reply,avail,climate}. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mqtt_client.h"

static const char *TAG = "net";
static esp_mqtt_client_handle_t s_client;
static volatile bool s_up;
static char s_topic[6][48];
enum { T_STATUS, T_EVENT, T_CMD, T_REPLY, T_AVAIL, T_CLIMATE };

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_up = true;
        esp_mqtt_client_publish(s_client, s_topic[T_AVAIL], "online", 0, 1, 1);
        esp_mqtt_client_subscribe(s_client, s_topic[T_CMD], 1);
        break;
    case MQTT_EVENT_DISCONNECTED:
        s_up = false;
        break;
    case MQTT_EVENT_DATA:
        /* Whole messages only, on the command topic, and never retained:
         * an old retained command must not run at every reconnect. */
        if (e->topic_len == (int)strlen(s_topic[T_CMD]) && memcmp(e->topic, s_topic[T_CMD], e->topic_len) == 0 &&
            e->current_data_offset == 0 && e->data_len == e->total_data_len && e->data_len < HV_CMD_MAX && !e->retain) {
            cmd_msg_t m = {.len = (uint16_t)e->data_len};
            memcpy(m.text, e->data, (size_t)e->data_len);
            if (xQueueSend(g_cmd_q, &m, 0) != pdTRUE) ESP_LOGW(TAG, "command queue full: dropped");
        }
        break;
    default:
        break;
    }
}

void net_init(const char *board)
{
    static const char *const name[] = {"status", "event", "cmd", "reply", "avail", "climate"};
    for (int i = 0; i < 6; i++) snprintf(s_topic[i], sizeof s_topic[i], "harvest/%s/%s", board, name[i]);
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = CONFIG_HARVEST_MQTT_URI,
        .credentials.username = CONFIG_HARVEST_MQTT_USER,
        .credentials.authentication.password = CONFIG_HARVEST_MQTT_PASSWORD,
        .session.last_will = {.topic = s_topic[T_AVAIL], .msg = "offline", .qos = 1, .retain = 1},
        .session.keepalive = 30,
    };
    if (strncmp(CONFIG_HARVEST_MQTT_URI, "mqtts://", 8) == 0 || strncmp(CONFIG_HARVEST_MQTT_URI, "wss://", 6) == 0) {
        cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }
    s_client = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_mqtt, NULL);
    esp_mqtt_client_start(s_client);
}

bool net_connected(void) { return s_up; }

static void pub(int t, const char *json, int len, int retain)
{
    if (s_up && len > 0) esp_mqtt_client_publish(s_client, s_topic[t], json, len, (t == T_STATUS || t == T_CLIMATE) ? 0 : 1, retain);
}

void net_publish_status(const char *json, int len) { pub(T_STATUS, json, len, 1); }
void net_publish_event(const char *json, int len) { pub(T_EVENT, json, len, 0); }
void net_publish_reply(const char *json, int len) { pub(T_REPLY, json, len, 0); }
void net_publish_climate(const char *json, int len) { pub(T_CLIMATE, json, len, 1); }
