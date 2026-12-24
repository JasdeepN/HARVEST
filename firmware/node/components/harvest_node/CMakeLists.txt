# ESP-IDF component: the same sources the host tests build (see ../../Makefile).
idf_component_register(SRCS "src/hn_node.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hv_link)
