/* What the controller's tasks share. Only the control task touches the
 * watering logic; the radio, MQTT and console hand it work through queues. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hv_link.h"
#include "hv_wiring.h"

#define HV_FW_VERSION "0.2.0"
#define HV_CMD_MAX 512

typedef struct {
    uint8_t mac[6];
    uint8_t len;
    uint8_t data[HV_LINK_MAX_LEN];
} radio_msg_t;

typedef struct {
    uint16_t len;
    char     text[HV_CMD_MAX];
} cmd_msg_t;

extern QueueHandle_t g_radio_q;   /* radio_msg_t, from the ESP-NOW receive callback */
extern QueueHandle_t g_cmd_q;     /* cmd_msg_t, from MQTT */

/* board.c: expanders, inputs, LED */
bool board_init(void);
void board_inputs_poll(void);                /* every 50 ms from the control task */
hv_tri_t board_float(int reservoir);
hv_tri_t board_leak(bool *fitted);
bool board_stop_pressed(void);
bool board_outputs_write(const bool out[HV_OUTPUTS_MAX], bool *read_back_ok);
void board_expanders_reset(bool hold);
void board_led(bool on);

/* air.c */
void air_init(void);
void air_read(float *temp_c, float *rh_pct, float *co2_ppm);   /* NAN for any it couldn't read */

/* radio.c: Wi-Fi station and ESP-NOW */
void radio_init(const hv_wiring_t *w);

/* store.c: flash */
bool store_load_wiring(hv_wiring_t *w);
bool store_save_wiring(const hv_wiring_t *w);
bool store_load_persist(hv_persist_t *p);
bool store_save_persist(const hv_persist_t *p);

/* net.c: MQTT */
void net_init(const char *board);
bool net_connected(void);
void net_publish_status(const char *json, int len);
void net_publish_event(const char *json, int len);
void net_publish_reply(const char *json, int len);

/* console.c: bench commands on the USB serial port */
void console_init(void);
/* The control task fills this every second for the console's status command. */
extern char g_last_status[16384];
