# spinel-race: build the TSan bridge against a Spinel checkout and test it.
#
#   make build                 the bridge and the Spinel it needs
#   make test                  test/race/*.rb under the detector
#   make upgrade_spinel        move SPINEL_COMMIT to the tip of SPINEL_BRANCH
#   make check-spinel-master   build and test against matz/spinel master
#
# SPINEL_DIR is a Spinel checkout (default ./spinel, cloned at SPINEL_COMMIT
# from SPINEL_REPO). The hooks this needs are not upstream yet: the pin is a
# commit of the fork's branch (README.md).
SPINEL_DIR ?= spinel
SPINEL_REPO ?= https://github.com/ydah/spinel.git
SPINEL_BRANCH ?= sync-hooks
SPINEL_MASTER_REPO ?= https://github.com/matz/spinel.git
SPINEL_COMMIT := $(shell cat SPINEL_COMMIT)
CC = clang
SPINEL_ABS = $(abspath $(SPINEL_DIR))

.PHONY: build test check-hooks spinel upgrade_spinel check-spinel-master clean

build: check-hooks build/race.o
	$(MAKE) -C $(SPINEL_DIR) event-hooks-archive

build/race.o: src/race.c
	@mkdir -p build
	$(CC) -O1 -g -fPIC -Wall -c src/race.c -o $@

$(SPINEL_DIR)/spinel:
	test -d $(SPINEL_DIR) || git clone $(SPINEL_REPO) $(SPINEL_DIR)
	git -C $(SPINEL_DIR) checkout --quiet $(SPINEL_COMMIT)
	$(MAKE) -C $(SPINEL_DIR) deps
	$(MAKE) -C $(SPINEL_DIR)

spinel: $(SPINEL_DIR)/spinel

# The hooks are detected at build time, not assumed from the pin.
check-hooks: $(SPINEL_DIR)/spinel
	@test -f $(SPINEL_DIR)/lib/sp_event.h || \
	  { echo "spinel-race: $(SPINEL_DIR) has no event hooks (lib/sp_event.h)"; exit 1; }
	@test -f $(SPINEL_DIR)/lib/sp_access.h && grep -q 'instrument=access' $(SPINEL_DIR)/src/main.c || \
	  { echo "spinel-race: $(SPINEL_DIR) has no --instrument=access"; exit 1; }
	@grep -q 'sp_sched_register_policy' $(SPINEL_DIR)/lib/sp_sched.h || \
	  { echo "spinel-race: $(SPINEL_DIR) has no scheduling policies (SPINEL_SCHED)"; exit 1; }
	@grep -q 'sp_hook_io_pair' $(SPINEL_DIR)/lib/sp_event.h && grep -q 'sp_share' $(SPINEL_DIR)/lib/sp_gc.h || \
	  { echo "spinel-race: $(SPINEL_DIR) has no interrupt and I/O hooks or no shared bit"; exit 1; }

test: build
	SPINEL_DIR=$(SPINEL_ABS) sh tools/race_test.sh
	SPINEL_DIR=$(SPINEL_ABS) sh tools/replay_test.sh

upgrade_spinel:
	git -C $(SPINEL_DIR) fetch --quiet $(SPINEL_REPO) $(SPINEL_BRANCH)
	git -C $(SPINEL_DIR) rev-parse FETCH_HEAD >SPINEL_COMMIT
	git -C $(SPINEL_DIR) checkout --quiet FETCH_HEAD
	$(MAKE) -C $(SPINEL_DIR) deps
	$(MAKE) -C $(SPINEL_DIR)
	$(MAKE) test

# Fails at check-hooks until the hooks are upstream.
check-spinel-master:
	test -d build/spinel-master || git clone --depth 1 $(SPINEL_MASTER_REPO) build/spinel-master
	git -C build/spinel-master pull --quiet --ff-only
	$(MAKE) -C build/spinel-master deps
	$(MAKE) -C build/spinel-master
	$(MAKE) SPINEL_DIR=build/spinel-master test

clean:
	rm -f build/race.o
