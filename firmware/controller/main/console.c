/* Bench commands on the USB serial port. This is the only way to change the
 * wiring: it needs someone with a cable at the board. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"

char g_last_status[16384];

static int cmd_wiring(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static hv_wiring_t w;
    static char buf[6144];
    memset(&w, 0, sizeof w);
    store_load_wiring(&w);
    int n = hv_wiring_json(&w, buf, sizeof buf);
    printf("%s\n", n > 0 ? buf : "(too long to print)");
    return 0;
}

static int cmd_wiring_set(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static hv_wiring_t w;
    static char line[6144];
    char note[160];
    memset(&w, 0, sizeof w);
    store_load_wiring(&w);
    printf("Paste the wiring JSON on one line:\n");
    if (!fgets(line, sizeof line, stdin)) return 1;
    size_t n = strcspn(line, "\r\n");
    if (!hv_wiring_apply(&w, line, n, note, sizeof note)) {
        printf("Not changed: %s\n", note);
        return 1;
    }
    if (!store_save_wiring(&w)) {
        printf("Not changed: couldn't save to flash\n");
        return 1;
    }
    printf("Saved. Restarting with the new wiring (every output starts off).\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("%s\n", g_last_status[0] ? g_last_status : "(no status yet)");
    return 0;
}

void console_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "harvest>";
    rc.max_cmdline_length = 256;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    if (esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl) != ESP_OK) return;
    const esp_console_cmd_t cmds[] = {
        {.command = "wiring", .help = "Print the bench wiring", .func = cmd_wiring},
        {.command = "wiring-set", .help = "Set the bench wiring from one line of JSON, then restart", .func = cmd_wiring_set},
        {.command = "status", .help = "Print the last status message", .func = cmd_status},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) esp_console_cmd_register(&cmds[i]);
    esp_console_register_help_command();
    esp_console_start_repl(repl);
}
