CC     := gcc
CFLAGS := -std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -O1 -Iinclude

HUB_BIN  := build/hub
FAKE_BIN := build/fake_sensor
LOG_TEST := build/test_log
SUP_BIN  := build/supervisor
LOGCAT_BIN := build/rtlogcat
HDRS     := include/roomtrace_msg.h
CJSON    := third_party/cjson

LIGHT_BIN := build/veml7700
CLIMATE_BIN := build/bme280
SENSOR_COMMON := src/util.c src/i2c.c src/loop.c src/sender.c src/health.c
SENSOR_HDRS := src/util.h src/i2c.h src/loop.h src/sender.h src/health.h

all: $(HUB_BIN) $(FAKE_BIN) $(LOG_TEST) $(SUP_BIN) $(LOGCAT_BIN) $(LIGHT_BIN) $(CLIMATE_BIN)

$(HUB_BIN): src/hub.c src/rtlog.c src/rtlog.h src/rss.c src/rss.h $(CJSON)/cJSON.c $(CJSON)/cJSON.h $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -I$(CJSON) src/hub.c src/rtlog.c src/rss.c $(CJSON)/cJSON.c -o $@ -lm

$(SUP_BIN): src/supervisor.c src/rtlog.c src/rtlog.h src/rss.c src/rss.h $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) src/supervisor.c src/rtlog.c src/rss.c -o $@

$(LOGCAT_BIN): src/rtlogcat.c src/rtlog.c src/rtlog.h
	@mkdir -p build
	$(CC) $(CFLAGS) src/rtlogcat.c src/rtlog.c -o $@

$(LOG_TEST): tests/test_log.c src/rtlog.c src/rtlog.h
	@mkdir -p build
	$(CC) $(CFLAGS) -Isrc tests/test_log.c src/rtlog.c -o $@

$(FAKE_BIN): tests/fake_sensor.c $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) tests/fake_sensor.c -o $@
$(LIGHT_BIN): src/rt_light.c src/veml7700.c src/veml7700.h $(SENSOR_COMMON) $(SENSOR_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE src/rt_light.c src/veml7700.c $(SENSOR_COMMON) -o $@ -lm

$(CLIMATE_BIN): src/rt_climate.c src/bme280.c src/bme280.h $(SENSOR_COMMON) $(SENSOR_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE src/rt_climate.c src/bme280.c $(SENSOR_COMMON) -o $@ -lm

test: all
	$(LOG_TEST)
	bash tests/test_hub.sh $(HUB_BIN) $(FAKE_BIN)
	bash tests/test_supervisor.sh $(SUP_BIN) $(HUB_BIN) $(FAKE_BIN)
	bash tests/test_deploy.sh $(SUP_BIN) $(HUB_BIN) $(FAKE_BIN)
	bash tests/test_logcat.sh $(LOGCAT_BIN) $(HUB_BIN) $(FAKE_BIN)
	python3 tests/test_soak_report.py $(LOGCAT_BIN) $(SUP_BIN) $(HUB_BIN) $(FAKE_BIN)

# Sanitizer findings exit 97/98 so they can never look like a passing exit 0 or 1.
asan: CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
asan: export ASAN_OPTIONS  := exitcode=98
asan: export UBSAN_OPTIONS := exitcode=97
asan: clean test

# Rebuilds first so valgrind never runs an ASan build.
memcheck: clean all
	valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=99 $(LOG_TEST)
	HUB_WRAP="valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=99" \
	  bash tests/test_hub.sh $(HUB_BIN) $(FAKE_BIN)
	SUP_WRAP="valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=99" \
	  bash tests/test_supervisor.sh $(SUP_BIN) $(HUB_BIN) $(FAKE_BIN)
	LOGCAT_WRAP="valgrind -q --leak-check=full --show-leak-kinds=all --error-exitcode=99" \
	  bash tests/test_logcat.sh $(LOGCAT_BIN) $(HUB_BIN) $(FAKE_BIN)

clean:
	rm -rf build

.PHONY: all test asan memcheck clean
