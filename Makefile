# Host tests only. The ARM binaries and the image are built by tools/build.sh.
CC ?= cc
BUILD := build/host
HOSTFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -g \
	-fsanitize=address,undefined -fno-sanitize-recover=all -Isrc/common -Isrc/cp4-mqtt
HEADERS := $(wildcard src/common/*.h src/cp4-mqtt/*.h tests/unit/*.h)
# Pure units: everything of cp4-mqtt that touches no file, socket or clock.
PURE := $(filter-out %/cp4-mqtt.c %/platform_linux.c,$(wildcard src/cp4-mqtt/*.c))
UNIT := $(patsubst tests/unit/%.c,$(BUILD)/unit/%,$(wildcard tests/unit/test_*.c))

.PHONY: test unit golden clean
test: unit

unit: $(UNIT)
	@for t in $(UNIT); do echo "== $$t"; $$t || exit 1; done

$(BUILD)/unit/%: tests/unit/%.c $(PURE) $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(HOSTFLAGS) -o $@ $< $(PURE)

golden:
	@mkdir -p $(BUILD)
	$(CC) $(HOSTFLAGS) -o $(BUILD)/gen_discovery tests/gen_discovery.c src/cp4-mqtt/contract.c
	$(BUILD)/gen_discovery > contract/discovery.json
	$(BUILD)/gen_discovery --no-upload > contract/discovery-no-upload.json

clean:
	rm -rf $(BUILD)
