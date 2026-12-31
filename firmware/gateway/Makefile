# Host build of the sensor gateway's logic and its tests: `make test`.
# The same sources build for the ESP32-C6 as the harvest_gateway component.
CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
GW = components/harvest_gateway
LINK = ../components/hv_link
LOGIC = ../controller/components/harvest_logic
APP = ../controller/components/harvest_app
NODE = ../node/components/harvest_node
SRC = $(GW)/src/gw.c $(LINK)/src/hv_link.c $(LOGIC)/src/hv_nodes.c $(LOGIC)/src/hv_ctrl.c $(LOGIC)/src/hv_climate.c \
      $(APP)/src/hv_jr.c $(APP)/src/hv_wiring.c $(NODE)/src/hn_node.c
INC = -I$(GW)/include -I$(LINK)/include -I$(LOGIC)/include -I$(APP)/include -I$(NODE)/include \
      -I../controller/test -I../node/test
OUT ?= build-host

test: $(OUT)/test_gateway
	rm -rf $(OUT)/payloads && mkdir -p $(OUT)/payloads
	$(OUT)/test_gateway $(OUT)/payloads
	python3 ../../tools/check_contract.py --firmware-payloads $(OUT)/payloads --expect harvest.readings

$(OUT)/%: test/%.c $(SRC) $(wildcard $(GW)/include/*.h $(LINK)/include/*.h $(LOGIC)/include/*.h $(APP)/include/*.h $(NODE)/include/*.h ../node/test/fake.h)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) $(INC) $< $(SRC) -o $@ -lm

clean:
	rm -rf build build-host

.PHONY: test clean
