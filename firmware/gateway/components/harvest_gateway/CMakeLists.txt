# ESP-IDF component: the same source the host tests build (see ../../Makefile).
idf_component_register(SRCS "src/gw.c"
                       INCLUDE_DIRS "include"
                       REQUIRES harvest_logic harvest_app hv_link)
