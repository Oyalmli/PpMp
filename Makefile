# PPMP 2. `make` builds ./ppmp, `make -j4 test` runs the tests. `make visualizer`
# builds the 3D visualizer, and `make -j2 test-visualizer` tests it.

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion

BUILD   := build

# The runtime, in the order it is pasted into compiled programs.
RT_H    := src/rt/ppmp.h src/rt/host.h
# These parts are only for them. The last ones work on values outside the stack.
RT_START := src/rt/threads.c src/rt/start.c
RT_REGS := src/rt/regs.h src/rt/text.h src/rt/wide.h
RT_C    := src/rt/mem.c src/rt/ntt.c src/rt/big.c src/rt/far.c src/rt/tape.c src/rt/map.c src/rt/io.c src/rt/ops.c src/rt/system.c src/rt/host.c src/rt/show.c

SRC     := src/main.c src/parse.c src/interp.c src/precompute.c src/fast.c src/compile.c src/load.c src/handover.c src/emit.c src/sweep.c src/ranges.c src/analyze.c src/session.c src/screen.c src/tui.c $(RT_C)
OBJ     := $(SRC:%.c=$(BUILD)/%.o) $(BUILD)/runtime_source.o $(BUILD)/runtime_objects.o

# The runtime is also compiled beforehand, for each kind of cell: its bits, and
# whether it can be below 0, or with 64 bits, whether it is a plain number. A
# program that is linked with that has the heads of these files only.
CELLS   := 64_0 64_1 32_0 32_1 16_0 16_1 8_0 8_1
# And once more for programs that use threads, for some of them.
CELLS_T := 64_0 32_1 16_1 16_0 8_0
RT_HEAD := src/rt/big.c src/rt/far.c src/rt/tape.c src/rt/io.c src/rt/host.c

ppmp: $(OBJ)
	$(CC) $(CFLAGS) -pthread -o $@ $(OBJ) $(if $(filter Linux,$(shell uname)),-ldl)

$(BUILD)/%.o: %.c $(wildcard src/*.h) $(RT_H)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# The runtime source as one C string, for `ppmp build` to write out.
$(BUILD)/embed: tools/embed.c
	@mkdir -p $(BUILD)
	$(CC) -O1 -o $@ $<

$(BUILD)/runtime_source.c: $(BUILD)/embed $(RT_H) $(RT_C) $(RT_START) $(RT_REGS)
	$(BUILD)/embed ppmp_runtime_source $(RT_H) $(RT_C) $(RT_START) $(RT_REGS) > $@
	$(BUILD)/embed ppmp_runtime_heads $(RT_H) -heads $(RT_HEAD) -whole $(RT_REGS) >> $@

# What CFLAGS says does not count here, since this is for the programs.
$(CELLS:%=$(BUILD)/rt_%.o): $(BUILD)/rt_%.o: src/rt/all.c $(RT_H) $(RT_C) $(RT_START)
	@mkdir -p $(BUILD)
	$(CC) -O3 -w -fPIE -ffunction-sections -DPPMP_APART -DPPMP_CELL_BITS=$(word 1,$(subst _, ,$*)) -DPPMP_CELL_SIGN=$(word 2,$(subst _, ,$*)) -c -o $@ $<

$(CELLS_T:%=$(BUILD)/rt_%_t.o): $(BUILD)/rt_%_t.o: src/rt/all.c $(RT_H) $(RT_C) $(RT_START)
	@mkdir -p $(BUILD)
	$(CC) -O3 -w -fPIE -ffunction-sections -DPPMP_APART -DPPMP_THREADS=1 -DPPMP_CELL_BITS=$(word 1,$(subst _, ,$*)) -DPPMP_CELL_SIGN=$(word 2,$(subst _, ,$*)) -c -o $@ $<

RT_OBJ  := $(CELLS:%=$(BUILD)/rt_%.o) $(CELLS_T:%=$(BUILD)/rt_%_t.o)
$(BUILD)/runtime_objects.c: $(BUILD)/embed $(RT_OBJ)
	$(BUILD)/embed -objects $(RT_OBJ) > $@

$(BUILD)/runtime_source.o $(BUILD)/runtime_objects.o: $(BUILD)/%.o: $(BUILD)/%.c src/compile.h
	$(CC) -O1 -c -o $@ $<

# The interpreter and the session as WebAssembly, for the visualizer. This
# needs a clang that knows wasm32, with wasm-ld beside it.
WASM_CC  ?= clang
WASM_SRC := src/parse.c src/interp.c src/session.c src/rt/mem.c src/rt/ntt.c src/rt/big.c src/rt/far.c src/rt/tape.c src/rt/map.c src/rt/io.c src/rt/ops.c src/rt/system.c src/wasm/api.c src/wasm/libc.c
$(BUILD)/ppmp.wasm: $(WASM_SRC) $(wildcard src/*.h src/wasm/include/*.h) $(RT_H)
	@mkdir -p $(BUILD)
	$(WASM_CC) --target=wasm32 -std=gnu11 -O3 -Wall -Wextra -mbulk-memory -mmutable-globals \
		-nostdlib -ffreestanding -isystem src/wasm/include \
		-Wl,--no-entry -Wl,--export=__stack_pointer -Wl,--strip-all -Wl,--max-memory=2147483648 \
		-Wl,-z,stack-size=1048576 -o $@ $(WASM_SRC)

# The visualizer: one page with everything in it. This needs bun.
visualizer: $(BUILD)/visualizer.html
$(BUILD)/visualizer.html: $(BUILD)/ppmp.wasm $(wildcard web/*.js web/*.jsx web/*.mjs web/*.css web/*.html web/components/ui/*.jsx examples/*.ppmp) web/node_modules
	bun web/build.mjs $(BUILD)/ppmp.wasm $@

web/node_modules: web/package-lock.json
	cd web && npm ci --ignore-scripts
	@touch $@

# Going back and undo, on random programs.
$(BUILD)/session_test: tests/session_test.c $(BUILD)/src/session.o $(BUILD)/src/interp.o $(BUILD)/src/parse.o $(RT_C:%.c=$(BUILD)/%.o)
	$(CC) $(CFLAGS) -o $@ $^

# The parts do not depend on each other, so -j runs them at the same time.
test: test-programs test-build test-klokkekabal test-handover test-show test-session test-view test-alloc test-big
test-programs: ppmp
	sh tests/run.sh
test-build: ppmp
	python3 tests/build_test.py
test-klokkekabal: ppmp
	python3 tests/klokkekabal.py
	python3 tests/klokkekabal_pappa.py
test-handover: ppmp
	python3 tests/handover_test.py
test-show: ppmp
	python3 tests/show_test.py
test-session: $(BUILD)/session_test
	$(BUILD)/session_test
test-view: ppmp
	python3 tests/tui.py
test-alloc: $(BUILD)/alloc_test
	$(BUILD)/alloc_test

test-big: $(BUILD)/big_test
	$(BUILD)/big_test

$(BUILD)/big_test: tests/big_test.c src/rt/mem.c src/rt/ntt.c src/rt/big.c src/rt/ppmp.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -o $@ $<

# The allocator of the WebAssembly build, compiled for this machine.
$(BUILD)/alloc_test: tests/alloc_test.c src/wasm/libc.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 -O2 -Wall -Wextra -o $@ $^

test-visualizer: test-wasm test-page
test-wasm: $(BUILD)/ppmp.wasm
	node tests/wasm_test.mjs
test-page: $(BUILD)/visualizer.html ppmp
	node tests/visualizer.mjs

clean:
	rm -rf $(BUILD) ppmp

.PHONY: visualizer test test-programs test-build test-klokkekabal test-handover test-show test-big test-session test-view test-alloc test-visualizer test-wasm test-page clean
