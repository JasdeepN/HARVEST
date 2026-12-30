# ESP-IDF component: the same sources the host tests build (see ../../Makefile).
# hv_link is shared with the sensor node: add ../components to
# EXTRA_COMPONENT_DIRS in the controller's project CMakeLists.
idf_component_register(SRCS "src/hv_ctrl.c" "src/hv_json.c" "src/hv_nodes.c" "src/hv_climate.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hv_link)
