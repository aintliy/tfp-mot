# test/benchmark/Makefile
# Builds the libpq benchmark binaries. Mirrors test/integration/Makefile
# for include paths and libpq linkage; no server-header FDW compilation
# needed (benchmarks are pure libpq clients).
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O2 -g
LDFLAGS  ?= -L/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -Wl,-rpath-link,/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -Wl,-rpath,/home/omm/openGauss/openGauss-server/mppdb_temp_install/lib \
            -lpq

INCLUDES := -I/home/omm/openGauss/openGauss-server/mppdb_temp_install/include \
            -I/usr/include/libxml2

BENCHES := bench_route_overhead

.PHONY: all bench clean
all: $(BENCHES)
bench: $(BENCHES)

bench_route_overhead: bench_route_overhead.cpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(BENCHES)
