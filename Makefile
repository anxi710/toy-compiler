# Flags
CXXFLAGS := -Wall -Wno-register -std=c++26
SANITIZERS := -fsanitize=address,undefined

# Debug flags
DEBUG ?= 1
ifeq ($(DEBUG), 0)
CXXFLAGS += -fno-rtti -O2
else
CXXFLAGS += -g -O0 -DDEBUG
endif

# Assemble Debug
VERBOSE ?= 0
ifeq ($(VERBOSE), 1)
CXXFLAGS += -DVERBOSE
endif

# Prefer Clang over Make's built-in g++, but respect CXX overrides.
ifeq ($(origin CXX),default)
CXX := $(or $(shell command -v clang++),g++)
endif

# Directories
TARGET_EXEC := toy_compiler
SRC_DIR := src
BUILD_DIR := build

# Source files
SRCS := $(filter-out $(SRC_DIR)/ast/accept.cpp, \
         $(shell find $(SRC_DIR) -name "*.cpp")) \
         $(SRC_DIR)/ast/accept.cpp

# Target files
OBJS := $(patsubst $(SRC_DIR)/%.cpp, $(BUILD_DIR)/%.o, $(SRCS))

# Header directories
INC_DIRS := $(shell find $(SRC_DIR) -type d)
INC_FLAGS := $(addprefix -I, $(INC_DIRS))

# Dependencies
DEPS := $(OBJS:.o=.d)
CPPFLAGS = $(INC_FLAGS) -MMD -MP

# Main target
$(BUILD_DIR)/$(TARGET_EXEC): $(OBJS)
	$(CXX) $(LDFLAGS) $(OBJS) -lpthread -ldl -o $@

# C++ source
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/ast/accept.o: $(SRC_DIR)/ast/accept.cpp

$(SRC_DIR)/ast/accept.cpp: $(SRC_DIR)/generate_accept.pl
	perl $< > $@

.PHONY: all test test-asan test-rv64 verbose bear clean clean-all

all: $(BUILD_DIR)/$(TARGET_EXEC)

test test-rv64: export TOY_COMPILER := $(BUILD_DIR)/$(TARGET_EXEC)

test: all
	python3 scripts/run_tests.py

# Keep instrumented objects separate. Exit 1 is expected for invalid input.
test-asan:
	ASAN_OPTIONS=detect_leaks=1:exitcode=2 UBSAN_OPTIONS=halt_on_error=1:exitcode=2 \
	$(MAKE) BUILD_DIR=$(BUILD_DIR)/asan \
		CXXFLAGS="$(CXXFLAGS) $(SANITIZERS) -fno-omit-frame-pointer" \
		LDFLAGS="$(LDFLAGS) $(SANITIZERS)" test

test-rv64: all
	python3 scripts/run_rv64_tests.py $(RV64_ARGS)

verbose:
	@VERBOSE=1 $(MAKE) all

bear:
	@$(MAKE) clean
	bear -- $(MAKE) all

clean:
	-rm -rf $(BUILD_DIR) *.ir symbol.txt *.s

clean-all:
	-rm -rf $(BUILD_DIR) compile_commands.json *.ir symbol.txt *.s

-include $(DEPS)
