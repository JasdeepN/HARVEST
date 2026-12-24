# Host build of the watering logic and its tests: `make test`.
# The same sources build for the ESP32-C6 as the harvest_logic component.
CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
LOGIC = components/harvest_logic
LINK = ../components/hv_link
SRC = $(LOGIC)/src/hv_ctrl.c $(LOGIC)/src/hv_json.c $(LOGIC)/src/hv_nodes.c $(LINK)/src/hv_link.c
OUT ?= build/host

test: $(OUT)/test_ctrl $(OUT)/test_nodes $(OUT)/test_json
	$(OUT)/test_ctrl
	$(OUT)/test_nodes
	rm -rf $(OUT)/payloads && mkdir -p $(OUT)/payloads
	$(OUT)/test_json $(OUT)/payloads
	python3 ../../tools/check_contract.py --firmware-payloads $(OUT)/payloads

$(OUT)/%: test/%.c $(SRC) $(wildcard $(LOGIC)/include/*.h $(LINK)/include/*.h test/*.h)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(LOGIC)/include -I$(LINK)/include -Itest $< $(SRC) -lm -o $@

clean:
	rm -rf build

.PHONY: test clean
