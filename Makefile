CC = cc
PYTHON = python
CPPFLAGS = -Iinclude -Ifcfs/include -Ifcfs/integration
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow -O2
LDFLAGS =
LDLIBS = -lm
SANFLAGS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -O1 -g

ADAPTIVE = src/mlfq.c src/aadrr.c
POLICIES = fcfs/src/fcfs.c fcfs/integration/team_fcfs.c priority/src/priority.c \
           round_robin/src/rr.c sjf_srtf/src/sjf.c sjf_srtf/src/srtf.c $(ADAPTIVE)
CORE = src/engine.c fcfs/src/workload.c fcfs/src/results.c $(POLICIES)
HEADERS = $(wildcard include/*.h fcfs/include/*.h src/*.h) fcfs/integration/team_fcfs.h

ifeq ($(OS),Windows_NT)
SHELL := cmd.exe
.SHELLFLAGS := /C
EXE = .exe
MKBUILD = if not exist build mkdir build
RUN_ADAPTIVE = build\test_adaptive.exe
RUN_ADAPTIVE_SAN = build\test_adaptive_sanitize.exe
else
EXE =
MKBUILD = mkdir -p build
RUN_ADAPTIVE = ./build/test_adaptive
RUN_ADAPTIVE_SAN = ./build/test_adaptive_sanitize
endif

SIM = build/simulator$(EXE)
SIM_SAN = build/simulator_sanitize$(EXE)
ADAPTIVE_TEST = build/test_adaptive$(EXE)
ADAPTIVE_SAN = build/test_adaptive_sanitize$(EXE)

.PHONY: all test test-integration test-adaptive test-legacy sanitize benchmark demo clean
all: $(SIM)

build:
	$(MKBUILD)

$(SIM): $(CORE) fcfs/src/main.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DTEAM_SIMULATOR $(CORE) fcfs/src/main.c $(LDFLAGS) $(LDLIBS) -o $@

$(SIM_SAN): $(CORE) fcfs/src/main.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANFLAGS) -DTEAM_SIMULATOR $(CORE) fcfs/src/main.c $(LDFLAGS) $(LDLIBS) -o $@

$(ADAPTIVE_TEST): $(ADAPTIVE) tests/test_adaptive.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(ADAPTIVE) tests/test_adaptive.c $(LDFLAGS) -o $@

$(ADAPTIVE_SAN): $(ADAPTIVE) tests/test_adaptive.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SANFLAGS) $(ADAPTIVE) tests/test_adaptive.c $(LDFLAGS) -o $@

test: test-legacy test-adaptive test-integration

test-legacy:
	$(PYTHON) tools/test_legacy.py --cc "$(CC)"

test-adaptive: $(ADAPTIVE_TEST)
	$(RUN_ADAPTIVE)

test-integration: $(SIM)
	$(PYTHON) tests/test_integration.py $(SIM)

sanitize: $(SIM_SAN) $(ADAPTIVE_SAN)
	$(RUN_ADAPTIVE_SAN)
	$(PYTHON) tests/test_integration.py $(SIM_SAN)

benchmark: $(SIM)
	$(PYTHON) tools/benchmark.py $(SIM) --output benchmark-results

demo: $(SIM)
	$(PYTHON) tools/benchmark.py $(SIM) --output build/demo --demo

clean:
	$(PYTHON) -c "import shutil; shutil.rmtree('build', ignore_errors=True)"
