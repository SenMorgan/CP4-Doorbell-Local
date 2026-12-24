# Host tests only. The ARM binaries and the image are built by tools/build.sh.
CC ?= cc
BUILD := build/host
HOSTFLAGS := -std=c11 -D_GNU_SOURCE -Wall -Wextra -Werror -g \
	-fsanitize=address,undefined -fno-sanitize-recover=all -Isrc/common -Isrc/cp4-mqtt
HEADERS := $(wildcard src/common/*.h src/cp4-mqtt/*.h tests/unit/*.h)
# Pure units: everything of cp4-mqtt that touches no file, socket or clock.
PURE := $(filter-out %/cp4-mqtt.c %/platform_linux.c,$(wildcard src/cp4-mqtt/*.c))
UNIT := $(patsubst tests/unit/%.c,$(BUILD)/unit/%,$(wildcard tests/unit/test_*.c))

# The real program for the host, with short times and every path below $CP4_TEST_ROOT.
FAKE_MD5 = $(shell md5sum tests/scenario/fake_vendor_exe | cut -c1-32)
SCENARIO = -DCP4_HOST_TEST -DTICK_MS=20 -DPUBACK_MS=400 -DFIRST_STATE_DEADLINE_MS=600 \
	-DSTATE_HEARTBEAT_MS=300 -DWIFI_MIN_INTERVAL_MS=100 -DNIGHT_SETTLE_MS=40 \
	-DCOMMAND_DEFAULT_MS=150 -DDISCOVERY_SETTLE_MS=50 -DCONNECT_TRIES=3 -DCONNECT_RETRY_MS=20 \
	-DMEM_RETRY_MS=40 -DBAT_EVERY_MS=100 -DPING_EVERY_MS=100 -DPINGRESP_MS=300 -DVENDOR_MD5='"$(FAKE_MD5)"'

.PHONY: test unit scenario env golden clean
test: unit scenario env

env:
	bash tests/test_check_env.sh

scenario: $(BUILD)/cp4-mqtt
	python3 -B -m unittest discover -s tests/scenario

$(BUILD)/cp4-mqtt: $(wildcard src/cp4-mqtt/*.c) $(HEADERS) tests/scenario/fake_vendor_exe Makefile
	@mkdir -p $(@D)
	$(CC) $(HOSTFLAGS) $(SCENARIO) -o $@ $(wildcard src/cp4-mqtt/*.c)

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
