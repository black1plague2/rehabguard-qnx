PYTHON ?= $(shell command -v python3 2>/dev/null || echo python)
# RehabGuard build.
#   make                      -> QNX 8.0 x86_64 binaries (QEMU), needs `source ~/qnx800/qnxsdp-env.sh`
#   make test-host            -> unit tests on the build host with gcc/clang
#   make sim                  -> host simulation binary build/host/hostsim (for host/bridge.py --sim)
#   make test-qnx             -> unit tests built for QNX (run them on the target)

ARCH    ?= x86_64
CC      := qcc
CFLAGS  := -Vgcc_nto$(ARCH) -std=gnu11 -O2 -Wall -Wextra -D_QNX_SOURCE
LDLIBS  := -lm
OUT     := build/$(ARCH)
COMMON  := src/common/safety.c src/common/model.c src/common/rx.c
HDRS    := $(wildcard src/common/*.h)

BINS := $(OUT)/rg-plant $(OUT)/rg-supervisor $(OUT)/rg-controller $(OUT)/rg-telemetry $(OUT)/rg-rogue

all: $(BINS)

$(OUT):
	mkdir -p $@

$(OUT)/rg-plant: src/plant/rg_plant.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/plant/rg_plant.c $(COMMON) $(LDLIBS)

$(OUT)/rg-supervisor: src/supervisor/rg_supervisor.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/supervisor/rg_supervisor.c $(COMMON) $(LDLIBS) -lslog2

$(OUT)/rg-controller: src/controller/rg_controller.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/controller/rg_controller.c $(COMMON) $(LDLIBS)

$(OUT)/rg-telemetry: src/telemetry/rg_telemetry.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/telemetry/rg_telemetry.c $(COMMON) $(LDLIBS) -lsocket

$(OUT)/rg-rogue: tools/rg_rogue.c $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ tools/rg_rogue.c

test-qnx: $(OUT)/rg-tests $(OUT)/rg-dose-tests $(OUT)/rg-rx-tests
$(OUT)/rg-rx-tests: tests/test_rx.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/test_rx.c $(COMMON) $(LDLIBS)
$(OUT)/rg-tests: tests/test_safety.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/test_safety.c $(COMMON) $(LDLIBS)
$(OUT)/rg-dose-tests: tests/test_dose.c $(COMMON) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ tests/test_dose.c $(COMMON) $(LDLIBS)

HOSTCC ?= gcc
test-host:
	mkdir -p build/host
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -o build/host/rg-tests tests/test_safety.c $(COMMON) -lm
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -o build/host/rg-dose-tests tests/test_dose.c $(COMMON) -lm
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -o build/host/rg-rx-tests tests/test_rx.c $(COMMON) -lm
	@total=0; for t in rg-tests rg-dose-tests rg-rx-tests; do \
	  out=$$(./build/host/$$t) || { echo "$$out"; echo "$$t FAILED"; exit 1; }; \
	  echo "$$out"; \
	  n=$$(echo "$$out" | sed -n 's/^\([0-9][0-9]*\) passed.*/\1/p' | tail -1); \
	  total=$$((total + n)); \
	done; \
	echo "C checks passed in total: $$total"
	$(PYTHON) -m unittest tests/test_ai.py tests/test_bridge.py

sim:
	mkdir -p build/host
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -o build/host/hostsim tools/hostsim.c $(COMMON) -lm

clean:
	rm -rf build

.PHONY: all clean sim test-host test-qnx
