# ESP-IDF component: the controller's decisions around the watering logic
# (commands, wiring, storage, inputs, outputs, air sensors, clock), built
# and tested on the PC too (see ../../Makefile).
idf_component_register(SRCS "src/hv_jr.c" "src/hv_cmd.c" "src/hv_wiring.c" "src/hv_store.c" "src/hv_io.c" "src/hv_plugs.c" "src/hv_climjson.c"
                       INCLUDE_DIRS "include"
                       REQUIRES harvest_logic)
