# contrib/TimeFluxPlus/mot/Makefile

MODULE_big = tfp_mot
OBJS = src/timeflux_mot_engine.o src/timeflux_mot_init.o src/timeflux_mot_init_og.o src/timeflux_mot_mirror_manager.o src/timeflux_mot_mirror_manager_og.o src/timeflux_mot_router.o src/timeflux_mot_router_og.o src/timeflux_mot_schema_syncer.o src/timeflux_mot_schema_syncer_og.o src/timeflux_mot_table_registry.o src/timeflux_mot_table_registry_og.o src/timeflux_mot_sql.o src/timeflux_mot_trigger.o src/timeflux_mot_trigger_og.o src/timeflux_mot_resource_guard.o src/timeflux_mot_resource_guard_og.o

EXTENSION = tfp_mot
DATA = sql/tfp_mot--1.0.sql
REGRESS =

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = contrib/TimeFluxPlus/mot
top_builddir = ../../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
override CPPFLAGS := $(filter-out -fPIE, $(CPPFLAGS)) -fPIC -DTFP_HAVE_POSTGRES -Iinclude -I../predictor/include
override CFLAGS := $(filter-out -fPIE, $(CFLAGS)) -fPIC
# openGauss bundles libstdc++ with max symbol version GLIBCXX_3.4.28; the system
# compiler (GCC 12) emits references to GLIBCXX_3.4.29 (e.g. __throw_bad_array_new_length).
# Build the .so with openGauss's bundled GCC 10.3 toolchain (which targets <=
# GLIBCXX_3.4.28) AND statically link libstdc++ so dlopen never has to resolve
# against the runtime libstdc++.so.6. The bundled toolchain ships libstdc++.a
# alongside; system GCC 12 does not.
#
# Note: Makefile.global sets only CC; the .cpp->.o implicit rule uses CXX
# (default g++), and Makefile.shlib's link rule uses CC. Override BOTH so
# compile and link use the bundled GCC 10.3. cc1plus itself needs gmp/mpc/
# mpfr/isl from the same bundle on LD_LIBRARY_PATH (cc1plus has no RPATH).
TFP_BUNDLED_GCC  := /home/omm/openGauss/binarylibs/buildtools/gcc10.3/gcc
TFP_BUNDLED_DEPS := /home/omm/openGauss/binarylibs/buildtools/gcc10.3
override CC  := $(TFP_BUNDLED_GCC)/bin/g++
override CXX := $(TFP_BUNDLED_GCC)/bin/g++
override LDFLAGS := $(LDFLAGS) -L$(TFP_BUNDLED_GCC)/lib64 -static-libstdc++
# Link against tfp_predictor.so for DT_NEEDED resolution of predictor's
# ShmemStore symbols (e.g. timeflux::predictor::ShmemStore::init_or_attach
# called from src/timeflux_mot_engine.cpp). openGauss loads extensions with
# RTLD_LOCAL, so predictor's symbols are NOT visible to tfp_mot.so via the
# global namespace — a previously-loaded predictor.so does not satisfy our
# strong references. -L../predictor finds it at link time (build order in
# test/integration/run.sh ensures predictor.so is built first);
# -Wl,-rpath,'$$ORIGIN' tells the runtime loader to look in the same
# directory as mot.so (both .so install to $INSTALL/lib/postgresql/).
override LDFLAGS := $(LDFLAGS) -L../predictor -l:tfp_predictor.so -Wl,-rpath,'$$ORIGIN'
export LD_LIBRARY_PATH := $(TFP_BUNDLED_DEPS)/gmp/lib:$(TFP_BUNDLED_DEPS)/mpc/lib:$(TFP_BUNDLED_DEPS)/mpfr/lib:$(TFP_BUNDLED_DEPS)/isl/lib:$(LD_LIBRARY_PATH)
endif
