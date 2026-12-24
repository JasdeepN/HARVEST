# Host build of the sensor node's logic and its tests: `make test`.
# The same sources build for the ESP32-C6 as the harvest_node component.
CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
NODE = components/harvest_node
LINK = ../components/hv_link
SRC = $(NODE)/src/hn_node.c $(LINK)/src/hv_link.c
OUT ?= build-host

CTRL = ../controller/components/harvest_logic
CTRL_SRC = $(CTRL)/src/hv_ctrl.c $(CTRL)/src/hv_nodes.c

test: $(OUT)/test_node $(OUT)/test_end_to_end
	$(OUT)/test_node
	$(OUT)/test_end_to_end

$(OUT)/%: test/%.c $(SRC) $(wildcard $(NODE)/include/*.h $(LINK)/include/*.h ../controller/test/check.h)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(NODE)/include -I$(LINK)/include -I../controller/test $< $(SRC) -o $@

# The node and the controller built together: a wake's radio bytes reach the
# watering logic.
$(OUT)/test_end_to_end: test/test_end_to_end.c $(SRC) $(CTRL_SRC) $(wildcard test/*.h $(CTRL)/include/*.h)
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(NODE)/include -I$(LINK)/include -I$(CTRL)/include -I../controller/test $< $(SRC) $(CTRL_SRC) -o $@

clean:
	rm -rf build

.PHONY: test clean
