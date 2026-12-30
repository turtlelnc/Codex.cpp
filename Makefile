.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

CONFIG ?= release
STATIC ?= 0
SQLITE ?= 0
MINIMAL ?= 0
PYTHON ?= python3
NODE ?= node
PKG_CONFIG ?= pkg-config

ifeq ($(CONFIG),release)
config_flags := -O2 -DNDEBUG
else ifeq ($(CONFIG),debug)
config_flags := -O0 -g
else
$(error CONFIG must be release or debug)
endif

$(foreach option,STATIC SQLITE MINIMAL,$(if $(filter 0 1,$($(option))),,$(error $(option) must be 0 or 1)))

override output := build-native/$(CONFIG)$(if $(filter 1,$(STATIC)),-static)$(if $(filter 1,$(SQLITE)),-sqlite)$(if $(filter 1,$(MINIMAL)),-minimal)
objects := $(output)/obj
generated := $(output)/generated

packages := libgit2 libcurl >= 7.85 libcrypto
ifeq ($(SQLITE),1)
packages += sqlite3 >= 3.31
sqlite_flags := -DCODEX_SQLITE=1
endif
ifeq ($(STATIC),1)
static_pkg_flag := --static
static_link_flag := -static
endif

# Both flags may be overridden for preinstalled libraries outside pkg-config.
ifeq ($(origin DEPS_CFLAGS),undefined)
dependency_probe := 1
DEPS_CFLAGS := $(shell $(PKG_CONFIG) --cflags '$(packages)' 2>/dev/null)
endif
ifeq ($(origin DEPS_LIBS),undefined)
dependency_probe := 1
DEPS_LIBS := $(shell $(PKG_CONFIG) $(static_pkg_flag) --libs '$(packages)' 2>/dev/null)
endif

common_cppflags := -I. $(DEPS_CFLAGS) $(sqlite_flags)
common_cxxflags := -std=c++17 $(config_flags) -pthread
common_cflags := -std=c11 $(config_flags) -pthread
miniweb_cppflags := -D_GNU_SOURCE -Iminiweb/src -Iminiweb/third_party -Iminiweb/third_party/quickjs

core_sources := src/core/json.cpp src/core/text.cpp src/core/files.cpp src/agent/protocol.cpp
http_sources := src/runtime/http.cpp
miniweb_sources := $(wildcard miniweb/src/*.cpp) miniweb/worker.cpp
quickjs_sources := $(addprefix miniweb/third_party/quickjs/,quickjs.c dtoa.c libregexp.c libunicode.c)
core_objects := $(addprefix $(objects)/,$(core_sources:.cpp=.o))
http_objects := $(addprefix $(objects)/,$(http_sources:.cpp=.o))
miniweb_objects := $(addprefix $(objects)/,$(miniweb_sources:.cpp=.o) $(quickjs_sources:.c=.o))
runtime_objects := $(core_objects) $(http_objects) $(miniweb_objects) $(objects)/generated/resources.o $(objects)/generated/prelude.o

generator := scripts/generate-native-resources.py
empty :=
space := $(empty) $(empty)
make_path = $(subst $(space),\$(space),$(1))
resource_inputs := $(wildcard web/*.html web/*.js web/*.css web/vendor/*.js web/vendor/*.css web/vendor/fonts/*.woff2) \
	skills/miniweb-computer-use/SKILL.md plugin/native.h $(wildcard plugin/creator/*) \
	$(wildcard docs/licenses/*.txt) miniweb/third_party/quickjs/LICENSE $(call make_path,$(BWRAP)) $(call make_path,$(BWRAP_LICENSE))

shell_quote = '$(subst ','"'"',$(1))'

.PHONY: all test clean check-deps FORCE
all: $(output)/codex-cpp

check-deps:
ifeq ($(dependency_probe),1)
	@$(PKG_CONFIG) --print-errors --exists '$(packages)' || { \
		echo 'Install the development packages or supply both DEPS_CFLAGS and DEPS_LIBS.' >&2; exit 1; }
endif

FORCE:

$(output)/build-flags: FORCE
	@mkdir -p "$(@D)"
	@printf '%s\n' $(foreach variable,CC CXX CPPFLAGS CFLAGS CXXFLAGS LDFLAGS LDLIBS DEPS_CFLAGS DEPS_LIBS BWRAP BWRAP_LICENSE resource_inputs,$(call shell_quote,$($(variable)))) > "$@.tmp"
	@if cmp -s "$@.tmp" "$@"; then rm -f "$@.tmp"; else mv -f "$@.tmp" "$@"; fi

$(generated)/resources.cpp: $(generator) $(resource_inputs) $(output)/build-flags
	$(PYTHON) $(generator) resources "$@" $(if $(BWRAP),--bwrap $(call shell_quote,$(BWRAP))) $(if $(BWRAP_LICENSE),--bwrap-license $(call shell_quote,$(BWRAP_LICENSE)))

$(generated)/prelude.cpp: $(generator) miniweb/src/prelude.js
	$(PYTHON) $(generator) prelude "$@"

$(miniweb_objects): private unit_cppflags := $(miniweb_cppflags)

$(objects)/%.o: %.cpp Makefile $(output)/build-flags | check-deps
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(unit_cppflags) $(common_cppflags) $(common_cxxflags) $(CXXFLAGS) -MMD -MP -c "$<" -o "$@"

$(objects)/%.o: %.c Makefile $(output)/build-flags | check-deps
	@mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(unit_cppflags) $(common_cppflags) $(common_cflags) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

$(objects)/generated/%.o: $(generated)/%.cpp Makefile $(output)/build-flags | check-deps
	@mkdir -p "$(@D)"
	$(CXX) $(CPPFLAGS) $(common_cppflags) $(common_cxxflags) $(CXXFLAGS) -MMD -MP -c "$<" -o "$@"

$(output)/codex-cpp: $(objects)/codex.o $(runtime_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS) -ldl -lm

ifeq ($(MINIMAL),1)
test: all
	"$(output)/codex-cpp" --help >/dev/null
	"$(output)/codex-cpp" --licenses >/dev/null
else
$(output)/codex-core-test: $(objects)/tests/core_test.o $(core_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(LDLIBS)

$(output)/codex-self-test: $(objects)/tests/agent_self_test.o $(runtime_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS) -ldl -lm

$(output)/codex-transport-test: $(objects)/tests/http_transport_test.o $(core_objects) $(http_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS)

test: all $(output)/codex-core-test $(output)/codex-self-test $(output)/codex-transport-test
	"$(output)/codex-core-test"
	"$(output)/codex-self-test"
	$(NODE) tests/cli_dispatch_test.cjs "$(output)/codex-cpp"
	$(NODE) tests/http_transport_test.cjs "$(output)/codex-transport-test"
endif

clean:
	@test ! -L build-native || { echo 'Refusing to clean through a symlinked build-native directory.' >&2; exit 1; }
	rm -rf -- "$(output)"

dependency_objects := $(runtime_objects) $(objects)/codex.o $(addprefix $(objects)/tests/,core_test.o agent_self_test.o http_transport_test.o)
-include $(dependency_objects:.o=.d)
