.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

CONFIG ?= release
STATIC ?= 0
SQLITE ?= 0
MINIMAL ?= 0
PYTHON ?= python3
NODE ?= node
PKG_CONFIG ?= pkg-config
system := $(shell uname -s)
executable_suffix :=
platform_libs := -ldl -lm

ifeq ($(CONFIG),release)
config_flags := -O2 -DNDEBUG
else ifeq ($(CONFIG),debug)
config_flags := -O0 -g
else
$(error CONFIG must be release or debug)
endif

$(foreach option,STATIC SQLITE MINIMAL,$(if $(filter 0 1,$($(option))),,$(error $(option) must be 0 or 1)))

override platform_output :=
ifneq ($(filter MINGW% MSYS% UCRT%,$(system)),)
executable_suffix := .exe
override platform_output := windows/
platform_libs := -lws2_32 -lbcrypt -ladvapi32 -lshell32
else ifeq ($(system),Darwin)
override platform_output := macos/
platform_libs :=
endif

override output := build-native/$(platform_output)$(CONFIG)$(if $(filter 1,$(STATIC)),-static)$(if $(filter 1,$(SQLITE)),-sqlite)$(if $(filter 1,$(MINIMAL)),-minimal)
objects := $(output)/obj
generated := $(output)/generated

packages := libgit2 libcurl >= 7.85
ifeq ($(executable_suffix),)
packages += libcrypto zlib
mini_sources := digest index object pack tree log status diff untracked
endif
ifeq ($(SQLITE),1)
packages += sqlite3 >= 3.31
sqlite_flags := -DCODEX_SQLITE=1
endif
ifeq ($(STATIC),1)
ifneq ($(system),Linux)
$(error STATIC=1 is only supported on Linux)
endif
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

common_cppflags := $(if $(mini_sources),-DCODEX_MINIGIT_READ=1) -I. $(DEPS_CFLAGS) $(sqlite_flags)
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
runtime_objects := $(core_objects) $(http_objects) $(miniweb_objects) $(addprefix $(objects)/minigit/,$(addsuffix .o,repository $(mini_sources))) $(objects)/generated/resources.o $(objects)/generated/prelude.o

application := $(output)/codex-cpp$(executable_suffix)
core_test := $(output)/codex-core-test$(executable_suffix)
self_test := $(output)/codex-self-test$(executable_suffix)
transport_test := $(output)/codex-transport-test$(executable_suffix)

generator := scripts/generate-native-resources.py
empty :=
space := $(empty) $(empty)
make_path = $(subst $(space),\$(space),$(1))
resource_inputs := $(wildcard web/*.html web/*.js web/*.css web/vendor/*.js web/vendor/*.css web/vendor/fonts/*.woff2) \
	skills/miniweb-computer-use/SKILL.md plugin/native.h $(wildcard plugin/creator/*) \
	$(wildcard docs/licenses/*.txt) miniweb/third_party/quickjs/LICENSE $(call make_path,$(BWRAP)) $(call make_path,$(BWRAP_LICENSE))

shell_quote = '$(subst ','"'"',$(1))'

.PHONY: all test clean check-deps FORCE
all: $(application)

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

$(application): $(objects)/codex.o $(runtime_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS) $(platform_libs)

ifeq ($(MINIMAL),1)
test: all
	"$(application)" --help >/dev/null
	"$(application)" --licenses >/dev/null
else
$(core_test): $(objects)/tests/core_test.o $(core_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(LDLIBS)

$(self_test): $(objects)/tests/agent_self_test.o $(runtime_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS) $(platform_libs)

$(transport_test): $(objects)/tests/http_transport_test.o $(core_objects) $(http_objects)
	$(CXX) $(LDFLAGS) $(static_link_flag) -pthread -o "$@" $^ $(DEPS_LIBS) $(LDLIBS) $(platform_libs)

test: all $(core_test) $(self_test) $(transport_test)
	"$(core_test)"
	"$(self_test)"
	$(NODE) tests/cli_dispatch_test.cjs "$(application)"
	$(NODE) tests/http_transport_test.cjs "$(transport_test)"
endif

clean:
	@test ! -L build-native || { echo 'Refusing to clean through a symlinked build-native directory.' >&2; exit 1; }
ifneq ($(platform_output),)
	@test ! -L "build-native/$(patsubst %/,%,$(platform_output))" || { echo 'Refusing to clean through a symlinked platform build directory.' >&2; exit 1; }
endif
	rm -rf -- "$(output)"

dependency_objects := $(runtime_objects) $(objects)/codex.o $(addprefix $(objects)/tests/,core_test.o agent_self_test.o http_transport_test.o)
-include $(dependency_objects:.o=.d)
