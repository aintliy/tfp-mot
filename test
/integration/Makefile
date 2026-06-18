# test/integration/Makefile
# Builds the C++ integration tests against libpq from mppdb_temp_install.
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O0 -g
# -rpath-link lets ld resolve libpq.so's indirect Kerberos deps at link time;
# -rpath embeds the same dir into the binary so runtime loader finds them too.
LDFLAGS  ?= -L/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -Wl,-rpath-link,/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -Wl,-rpath,/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -lpq

# tfp_mot_fdw.so is a server-loadable FDW module, so it needs the openGauss
# server headers (postgres.h, foreign/fdwapi.h, etc.) AND the build
# defines that real FDW extensions (postgres_fdw) use, otherwise the
# headers reference structs that are only forward-declared without
# DSTREAMPLAN / DPGXC / etc. See contrib/postgres_fdw/Makefile.
FDW_CXXFLAGS := $(CXXFLAGS) \
                -D_GLIBCXX_USE_CXX11_ABI=0 -fsigned-char -DSTREAMPLAN -DPGXC \
                -DENABLE_GSTRACE -D_REENTRANT -D_THREAD_SAFE \
                -D_POSIX_PTHREAD_SEMANTICS -D_GNU_SOURCE -DOPENEULER_MAJOR \
                -DENABLE_OPENSSL3 -DZSTD_STATIC_LINKING_ONLY -DUSE_SPQ

INCLUDES := -I/home/omm/openGauss/openGauss-server/mppdb_temp_install/include \
            -I/home/omm/openGauss/openGauss-server/src/include \
            -I/home/omm/openGauss/openGauss-server/src/lib/gstrace \
            -I/home/omm/openGauss/binarylibs/kernel/dependency/openssl/comm/include \
            -I/home/omm/openGauss/binarylibs/kernel/dependency/kerberos/comm/include \
            -I/home/omm/openGauss/binarylibs/kernel/dependency/cjson/comm/include \
            -I/usr/include/libxml2

TESTS := test_mot_disabled test_spi_backend test_mirror_create test_mirror_drop test_trigger_register test_write_fanout test_read_routing test_schema_drift test_fdw_noop test_resource_guard test_mirror_repopulate

.PHONY: all test clean
all: $(TESTS)

test_mot_disabled: test_mot_disabled.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_spi_backend: test_spi_backend.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_mirror_create: test_mirror_create.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_mirror_drop: test_mirror_drop.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_trigger_register: test_trigger_register.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_write_fanout: test_write_fanout.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_read_routing: test_read_routing.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_schema_drift: test_schema_drift.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_fdw_noop: test_fdw_noop.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_resource_guard: test_resource_guard.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

test_mirror_repopulate: test_mirror_repopulate.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

tfp_mot_fdw.so: tfp_mot_fdw.cpp
	$(CXX) $(FDW_CXXFLAGS) $(INCLUDES) -shared -fPIC -o $@ $< $(LDFLAGS)

test: $(TESTS)

clean:
	rm -f $(TESTS) tfp_mot_fdw.so
