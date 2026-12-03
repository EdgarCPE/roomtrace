CC     := gcc
CFLAGS := -std=c17 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -O1 -Iinclude

HUB_BIN := build/hub

all: $(HUB_BIN)

$(HUB_BIN): src/hub.c
	@mkdir -p build
	$(CC) $(CFLAGS) $^ -o $@

clean:
	rm -rf build

.PHONY: all clean
