CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Werror -pedantic
PYTHON ?= $(if $(wildcard .venv/bin/python),.venv/bin/python,python3)
MESH := $(wildcard app/mesh/*.c)
MESH_HEADERS := $(wildcard app/mesh/*.h)
UFBT ?= ufbt
ifneq ($(wildcard .venv/bin/ufbt),)
UFBT := $(abspath .venv/bin/ufbt)
endif
ifneq ($(wildcard .ufbt/current),)
export UFBT_HOME := $(abspath .ufbt)
endif

.PHONY: check firmware
check: build/replay build/test_mesh build/test_identity build/tx_host
	$(PYTHON) tests/check.py $<
	./build/test_mesh
	./build/test_identity
	$(PYTHON) tests/check_tx.py

build/test_mesh: tests/mesh_vectors.h
build/test_mesh build/test_identity: build/%: tests/%.c $(MESH) $(MESH_HEADERS)
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $(filter %.c,$^) -o $@

build/tx_host: tests/tx_host.c app/phy/tx.c app/phy/tx.h $(MESH) $(MESH_HEADERS)
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $(filter %.c,$^) -o $@

build/replay: tests/replay.c app/phy/stream.c app/phy/stream.h
	mkdir -p build
	$(CC) -std=c11 -D_POSIX_C_SOURCE=200809L $(CFLAGS) tests/replay.c app/phy/stream.c -o $@

app/fixture.inc: tests/vectors.py
	$(PYTHON) $< > $@.tmp && mv $@.tmp $@

firmware: app/fixture.inc
	cd app && $(UFBT)
