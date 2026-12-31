# Standalone build. No application, libgit2 or CMake dependencies.
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
CXX ?= c++
AR ?= ar
PKG_CONFIG ?= pkg-config
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic
out := ../build-native/minigit
lib := $(out)/libminigit.a
objects := $(addprefix $(out)/,repository.o digest.o index.o object.o pack.o tree.o log.o status.o diff.o untracked.o write.o)
tests := $(addprefix $(out)/,metadata_test index_test tree_test)
deps_cflags = $(shell $(PKG_CONFIG) --cflags libcrypto zlib)
deps_libs = $(shell $(PKG_CONFIG) --libs libcrypto zlib)

.PHONY: all test interop clean check-deps
all: $(out)/minigit
check-deps:
	@$(PKG_CONFIG) --print-errors --exists libcrypto zlib
$(out)/%.o: %.cpp Makefile | check-deps
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(deps_cflags) $(CXXFLAGS) -std=c++17 -MMD -MP -c $< -o $@
$(lib): $(objects)
	$(AR) rcs $@ $^
$(out)/minigit: $(out)/main.o $(lib)
	$(CXX) $(LDFLAGS) $^ $(deps_libs) $(LDLIBS) -o $@
$(tests): $(out)/%: $(out)/%.o $(lib)
	$(CXX) $(LDFLAGS) $^ $(deps_libs) $(LDLIBS) -o $@
test: all $(tests)
	@set -e; for test in $(tests); do "$$test"; done
interop: test
	python3 cli_interop.py $(out)/minigit
clean:
	@test ! -L ../build-native && rm -rf ../build-native/minigit
-include $(wildcard $(out)/*.d)
