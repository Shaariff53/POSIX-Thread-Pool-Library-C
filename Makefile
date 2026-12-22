CC      := gcc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Werror -pthread -Iinclude
LDFLAGS := -pthread

BUILD_DIR := build
LIB_SRC   := src/threadpool.c
LIB_OBJ   := $(BUILD_DIR)/threadpool.o

TARGETS := $(BUILD_DIR)/demo_basic \
           $(BUILD_DIR)/demo_dynamic \
           $(BUILD_DIR)/tests \
           $(BUILD_DIR)/benchmark

.PHONY: all clean test tsan asan bench charts demos

all: $(TARGETS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(LIB_OBJ): $(LIB_SRC) include/threadpool.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $(LIB_SRC) -o $(LIB_OBJ)

$(BUILD_DIR)/demo_basic: demos/demo_basic.c $(LIB_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) demos/demo_basic.c $(LIB_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/demo_dynamic: demos/demo_dynamic.c $(LIB_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) demos/demo_dynamic.c $(LIB_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/tests: tests/tests.c $(LIB_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/tests.c $(LIB_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/benchmark: src/benchmark.c $(LIB_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/benchmark.c $(LIB_OBJ) $(LDFLAGS) -o $@

demos: $(BUILD_DIR)/demo_basic $(BUILD_DIR)/demo_dynamic
	./$(BUILD_DIR)/demo_basic
	./$(BUILD_DIR)/demo_dynamic

test: $(BUILD_DIR)/tests
	./$(BUILD_DIR)/tests

# ThreadSanitizer build: detects data races and lock-order issues.
tsan: | $(BUILD_DIR)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize=thread -Iinclude \
		$(LIB_SRC) tests/tests.c -pthread -fsanitize=thread -o $(BUILD_DIR)/tests_tsan
	./$(BUILD_DIR)/tests_tsan

# AddressSanitizer + UndefinedBehaviorSanitizer build: detects memory leaks & UAF.
asan: | $(BUILD_DIR)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -pthread -fsanitize=address,undefined -Iinclude \
		$(LIB_SRC) tests/tests.c -pthread -fsanitize=address,undefined -o $(BUILD_DIR)/tests_asan
	./$(BUILD_DIR)/tests_asan

# Note on Valgrind Helgrind (run manually after building tests):
#   valgrind --tool=helgrind ./build/tests
#   valgrind --leak-check=full ./build/tests

bench: $(BUILD_DIR)/benchmark
	./$(BUILD_DIR)/benchmark all --repeats 5 --csv results.csv

charts: results.csv
	python3 scripts/plot_results.py --csv results.csv --outdir docs

clean:
	rm -rf $(BUILD_DIR)

# ---- Browser GUI (gui/) --------------------------------------------------
# Live dashboard of a real pool: make gui  ->  http://127.0.0.1:8090
.PHONY: gui gui-build

$(BUILD_DIR)/gui_engine: src/gui_engine.c $(LIB_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/gui_engine.c $(LIB_OBJ) $(LDFLAGS) -o $@

gui-build: $(TARGETS) $(BUILD_DIR)/gui_engine

gui: gui-build
	python3 gui/server.py
