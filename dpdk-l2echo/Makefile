# --- Variables ---
CXX = g++
CXXFLAGS = -O3 -march=native -std=c++17 -g -Wall -Wextra
TEST_CXXFLAGS = -O2 -std=c++17 -g -Wall -Wextra

# Project Structure
SRC_DIR = src
TEST_DIR = tests
BUILD_DIR = build

# --- DPDK Flags (lazy-evaluated only for DPDK targets) ---
PKG_CONFIG = pkg-config
DPDK_CFLAGS = $(shell $(PKG_CONFIG) --cflags libdpdk)
DPDK_LIBS = $(shell $(PKG_CONFIG) --libs libdpdk)

# Combine all flags
CFLAGS = $(CXXFLAGS) $(DPDK_CFLAGS)
LDFLAGS = $(DPDK_LIBS)

# --- Targets ---

# Default target: build both DPDK apps
all: $(BUILD_DIR)/l2_echo $(BUILD_DIR)/l2_multi_echo

$(BUILD_DIR)/l2_echo: $(SRC_DIR)/l2_echo.cpp $(SRC_DIR)/l2_echo_logic.hpp
	@echo "--- Compiling l2_echo ---"
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CFLAGS) -o $@ $< $(LDFLAGS)
	@echo "--- Build Complete: $(BUILD_DIR)/l2_echo ---"

$(BUILD_DIR)/l2_multi_echo: $(SRC_DIR)/l2_multi_echo.cpp $(SRC_DIR)/l2_echo_logic.hpp
	@echo "--- Compiling l2_multi_echo ---"
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CFLAGS) -o $@ $< $(LDFLAGS)
	@echo "--- Build Complete: $(BUILD_DIR)/l2_multi_echo ---"

# Offline unit tests (works without DPDK installed)
$(BUILD_DIR)/test_l2_echo_logic: $(TEST_DIR)/test_l2_echo_logic.cpp $(SRC_DIR)/l2_echo_logic.hpp
	@echo "--- Compiling l2_echo_logic unit tests ---"
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(TEST_CXXFLAGS) -I$(SRC_DIR) -o $@ $<

test: $(BUILD_DIR)/test_l2_echo_logic
	@echo "--- Running l2_echo_logic unit tests ---"
	./$(BUILD_DIR)/test_l2_echo_logic

clean:
	@echo "--- Cleaning build files ---"
	rm -rf $(BUILD_DIR)

.PHONY: all test clean
