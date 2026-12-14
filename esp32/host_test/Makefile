# Host unit tests for the firmware modules that have no ESP-IDF dependency.
# Usage: make -C esp32/host_test

CC ?= gcc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
APP := ../gps_env_beacon/main
COMP := ../components/van_beacon
INCLUDES := -I$(APP) -I$(COMP)/include
SRCS := test_main.c $(APP)/nmea.c $(APP)/gps_env_frame.c $(APP)/bme680_calc.c $(COMP)/vb_frame.c
BUILD := build

.PHONY: test clean
test: $(BUILD)/host_tests
	./$(BUILD)/host_tests

$(BUILD)/host_tests: $(SRCS) $(wildcard $(APP)/*.h) $(wildcard $(COMP)/include/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(INCLUDES) -o $@ $(SRCS) -lm

clean:
	rm -rf $(BUILD)
