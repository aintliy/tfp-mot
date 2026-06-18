# test/unit/Makefile
# Builds and runs the M0 standalone unit tests (no openGauss server).
# F001: test_types, test_guc (header-only — single-file build)
# F002: test_engine             (links against src/timeflux_mot_engine.cpp +
#                                src/timeflux_mot_table_registry.cpp +
#                                src/timeflux_mot_mirror_manager.cpp)
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O0 -g -pthread
LDFLAGS  ?= -pthread

MOT_DIR  := $(abspath $(CURDIR)/../..)
INCLUDES := -I$(MOT_DIR)/include

ENGINE_SRCS := \
    $(MOT_DIR)/src/timeflux_mot_engine.cpp \
    $(MOT_DIR)/src/timeflux_mot_table_registry.cpp \
    $(MOT_DIR)/src/timeflux_mot_mirror_manager.cpp \
    $(MOT_DIR)/src/timeflux_mot_router.cpp \
    $(MOT_DIR)/src/timeflux_mot_resource_guard.cpp

TESTS := test_types test_guc test_engine test_fake_backend test_mirror_manager test_table_registry test_trigger_helpers test_trigger_fanout test_router test_resource_guard

.PHONY: all test clean
all: $(TESTS)

test_types: test_types.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $<

test_guc: test_guc.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $<

test_engine: test_engine.cpp $(ENGINE_SRCS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_fake_backend: test_fake_backend.cpp fake_mirror_backend.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $<

test_mirror_manager: test_mirror_manager.cpp $(ENGINE_SRCS) fake_mirror_backend.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_table_registry: test_table_registry.cpp $(ENGINE_SRCS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_trigger_helpers: test_trigger_helpers.cpp $(ENGINE_SRCS) fake_mirror_backend.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_trigger_fanout: test_trigger_fanout.cpp $(ENGINE_SRCS) fake_mirror_backend.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_router: test_router.cpp $(ENGINE_SRCS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test_resource_guard: test_resource_guard.cpp $(ENGINE_SRCS) fake_mirror_backend.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $^

test: $(TESTS)
	@for t in $(TESTS); do \
		echo "==> running $$t"; \
		./$$t || exit 1; \
	done

clean:
	rm -f $(TESTS)
