CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Werror -pedantic
CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -Werror -Wno-unused-parameter
PYTHON ?= $(if $(wildcard .venv/bin/python),.venv/bin/python,python3)
MESH := $(wildcard app/mesh/*.c)
MESH_HEADERS := $(wildcard app/mesh/*.h)
ENGINE := $(wildcard app/engine/*.cpp app/engine/vendor/*.cpp)
ENGINE_HEADERS := $(wildcard app/engine/*.h app/engine/vendor/*.h)
ENGINE_C := $(MESH:app/mesh/%.c=build/engine-%.o)
UFBT ?= ufbt
ifneq ($(wildcard .venv/bin/ufbt),)
UFBT := $(abspath .venv/bin/ufbt)
endif
ifneq ($(wildcard .ufbt/current),)
export UFBT_HOME := $(abspath .ufbt)
endif

.PHONY: check firmware
check: build/replay build/test_mesh build/test_identity build/tx_host build/test_engine build/test_stream build/test_tx_power
	$(PYTHON) tests/check.py $<
	./build/test_mesh
	./build/test_identity
	./build/test_stream
	./build/test_tx_power
	./build/test_engine
	$(PYTHON) tests/check_tx.py

build/engine-%.o: app/mesh/%.c $(MESH_HEADERS)
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) -c $< -o $@

build/test_engine: tests/test_engine.cpp $(ENGINE) $(ENGINE_HEADERS) app/phy/profile.h $(ENGINE_C)
	mkdir -p build
	$(CXX) -std=c++17 $(CXXFLAGS) $(filter %.cpp %.o,$^) -o $@

build/test_mesh: tests/mesh_vectors.h app/discovery.h
build/test_mesh build/test_identity: build/%: tests/%.c $(MESH) $(MESH_HEADERS)
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $(filter %.c,$^) -o $@

build/test_tx_power: tests/test_tx_power.c app/phy/tx_power.h
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $< -o $@

build/tx_host: tests/tx_host.c app/phy/tx.c app/phy/tx.h app/phy/profile.h $(MESH) $(MESH_HEADERS)
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $(filter %.c,$^) -o $@

build/test_stream: tests/test_stream.c app/phy/stream.c app/phy/stream.h
	mkdir -p build
	$(CC) -std=c11 $(CFLAGS) $(filter %.c,$^) -o $@

build/replay: tests/replay.c app/phy/stream.c app/phy/stream.h
	mkdir -p build
	$(CC) -std=c11 -D_POSIX_C_SOURCE=200809L $(CFLAGS) tests/replay.c app/phy/stream.c -o $@

app/fixture.inc: tests/vectors.py
	$(PYTHON) $< > $@.tmp && mv $@.tmp $@

firmware: app/fixture.inc
	cd app && $(UFBT)
