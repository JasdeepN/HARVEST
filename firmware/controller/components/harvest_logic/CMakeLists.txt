# ESP-IDF component: the same sources the host tests build (see ../../Makefile).
idf_component_register(SRCS "src/hv_ctrl.c" "src/hv_json.c"
                       INCLUDE_DIRS "include")
