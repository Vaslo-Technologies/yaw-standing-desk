# Host test of the light logic: request handling and the tunable-white mix
# (no ESP-IDF needed).
#   make -C test_host        build and run
#   make -C test_host clean
CFLAGS ?= -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1
PROTO = ../../../../../shared/components/hatbus_proto/include
DIMMER = ../../hat_dimmer
SRC = test_light.c ../hat_light_logic.c $(DIMMER)/hat_dimmer_curve.c
BUILD ?= build

run: $(BUILD)/hat_light_test
	$(BUILD)/hat_light_test

$(BUILD)/hat_light_test: $(SRC) ../include/hat_light_logic.h $(PROTO)/hatbus_proto.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I../include -I$(PROTO) -I$(DIMMER)/include -o $@ $(SRC) -lm

clean:
	rm -f $(BUILD)/hat_light_test

.PHONY: run clean
