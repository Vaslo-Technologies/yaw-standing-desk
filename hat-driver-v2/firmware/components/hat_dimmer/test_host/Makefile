# Host test of the hat_dimmer gamma / fade math (no ESP-IDF needed).
#   make -C test_host        build and run
#   make -C test_host clean
CFLAGS ?= -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O1
SRC = test_curve.c ../hat_dimmer_curve.c
BUILD ?= build

run: $(BUILD)/hat_dimmer_test
	$(BUILD)/hat_dimmer_test

$(BUILD)/hat_dimmer_test: $(SRC) ../include/hat_dimmer_curve.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -I../include -o $@ $(SRC) -lm

clean:
	rm -f $(BUILD)/hat_dimmer_test

.PHONY: run clean
