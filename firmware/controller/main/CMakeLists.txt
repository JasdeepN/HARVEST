idf_component_register(SRCS "app_main.c" "board.c" "air.c" "radio.c" "store.c" "net.c" "console.c" "plugs.c"
                       INCLUDE_DIRS "."
                       REQUIRES harvest_logic harvest_app hv_link esp_wifi esp_event esp_netif nvs_flash
                                mqtt esp_driver_i2c esp_driver_gpio esp_timer console esp_system esp_http_client)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
