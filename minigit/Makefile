# Standalone build. No application or CMake dependencies.
.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
CXX ?= c++
AR ?= ar
PKG_CONFIG ?= pkg-config
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic
HTTP ?= 0
out := ../build-native/minigit$(if $(filter 1,$(HTTP)),-http)
lib := $(out)/libminigit.a
objects := $(addprefix $(out)/,repository.o digest.o index.o object.o pack.o tree.o log.o status.o diff.o untracked.o write.o merge.o hosted.o)
tests := $(addprefix $(out)/,metadata_test index_test tree_test)
packages := zlib
cli := $(out)/main.o
ifeq ($(HTTP),1)
cli += $(out)/remote.o $(out)/transfer_pack.o
ifneq ($(OS),Windows_NT)
cli += $(out)/ssh.o
CPPFLAGS += -DMINIGIT_SSH=1
endif
packages += libcurl
CPPFLAGS += -DMINIGIT_HTTP=1
endif
ifeq ($(OS),Windows_NT)
LDLIBS += -lbcrypt
else
packages += libcrypto
endif
deps_cflags = $(shell $(PKG_CONFIG) --cflags $(packages))
deps_libs = $(shell $(PKG_CONFIG) --libs $(packages))

.PHONY: all test interop clean check-deps
all: $(out)/minigit
check-deps:
	@$(PKG_CONFIG) --print-errors --exists $(packages)
$(out)/%.o: %.cpp Makefile | check-deps
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(deps_cflags) $(CXXFLAGS) -std=c++17 -MMD -MP -c $< -o $@
$(lib): $(objects)
	$(AR) rcs $@ $^
$(out)/minigit: $(cli) $(lib)
	$(CXX) $(LDFLAGS) $^ $(deps_libs) $(LDLIBS) -o $@
$(tests): $(out)/%: $(out)/%.o $(lib)
	$(CXX) $(LDFLAGS) $^ $(deps_libs) $(LDLIBS) -o $@
test: all $(tests)
	@set -e; for test in $(tests); do "$$test"; done
interop: test
	python3 cli_interop.py $(out)/minigit
	python3 write_interop.py $(out)/minigit
	python3 merge_interop.py $(out)/minigit
ifeq ($(HTTP),1)
	python3 remote_interop.py $(out)/minigit
ifneq ($(OS),Windows_NT)
	python3 ssh_interop.py $(out)/minigit
endif
endif
clean:
	@test ! -L ../build-native && rm -rf ../build-native/minigit$(if $(filter 1,$(HTTP)),-http)
-include $(wildcard $(out)/*.d)
