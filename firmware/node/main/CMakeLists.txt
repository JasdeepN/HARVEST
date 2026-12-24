idf_component_register(SRCS "main.c" "ads1115.c" "ds18b20.c"
                       INCLUDE_DIRS "."
                       REQUIRES harvest_node hv_link esp_wifi esp_event nvs_flash esp_adc
                                esp_driver_i2c esp_driver_gpio esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror)
