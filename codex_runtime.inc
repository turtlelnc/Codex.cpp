// codex.cpp
// C++17 Codex-style coding agent runtime; module composition for the executable and integration tests.
// Inspired by the public architecture of OpenAI Codex CLI, but not a line-by-line port.
//
// Goals preserved from the public design:
//   - Responses API function_call / function_call_output loop
//   - ToolRouter-style separation between model-visible specs and runtimes
//   - approval + sandbox policy layer
//   - session/turn/tool event JSONL rollout
//   - resumable local transcript
//   - shell/read/list/write/apply_patch tools
//   - JSON event output for automation
//
// Plugin services compose the model, Agent, tools, prompts, journal and WebUI.
// OS isolation and account/project authorization remain trusted host infrastructure.
//
// Build (CMake automatically compiles and links MiniGit):
//   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
//   cmake --build build --parallel 2
//
// Run:
//   OPENAI_API_KEY=... ./codex-cpp --root . "fix the failing tests"
//
// Model transport uses embedded libcurl; restricted execution also needs an OS sandbox.
#include <algorithm>
#include "minigit/repository.h"
#include "minigit/write.h"
#include "minigit/merge.h"
#include "minigit/hosted.h"
#include "minigit/diff.h"
#include "minigit/log.h"
#include "minigit/untracked.h"
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <thread>
#include <future>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>
#if defined(_WIN32)
#include <direct.h>
#include <process.h>
#include <io.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#if defined(__APPLE__)
#include <spawn.h>
#else
#include <sys/syscall.h>
#endif
#include <signal.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif
#include "src/runtime/terminal.hpp"
#include "src/runtime/http.hpp"
#include <curl/curl.h>
namespace fs = std::filesystem;
#if !defined(_WIN32)
static void request_tui_interrupt(int){tui_interrupt_requested=1;}
#endif
#include "src/core/files.hpp"
#include "src/core/json.hpp"
#include "src/core/text.hpp"
#include "src/runtime/platform.inc"
#include "src/runtime/process.inc"
#include "src/runtime/portable_paths.inc"
#include "src/agent/context.inc"
#include "src/runtime/temporary_files.inc"
#include "src/runtime/command.inc"
#include "src/runtime/workspace.inc"
#include "src/runtime/auth.inc"
#include "src/agent/protocol.hpp"
#include "src/plugins/plugin.inc"
#include "src/runtime/policy.inc"
#include "src/runtime/session.inc"
#include "src/cli/session_commands.inc"
#include "src/tools/runtime.inc"
#include "src/plugins/plugins.inc"
#include "src/tools/workspace.inc"
#include "src/git/git_tools.inc"
#include "src/tools/router.inc"
#include "src/tools/mcp.inc"
#include "src/agent/quota.inc"
#include "src/agent/client.inc"
#include "src/agent/models.inc"
#include "src/tools/design_review.inc"
#include "src/agent/prompt.inc"
#include "src/cli/tui.inc"
#include "src/cli/frontend_bridge.inc"
#include "src/cli/options.inc"
#include "src/agent/history.inc"
#include "src/cli/provider.inc"
#include "src/plugins/plugin_native.inc"
#include "src/cli/remote.inc"
#include "src/web/web.inc"
#include "src/team/team_client.inc"
#include "src/team/team_tui.inc"
#include "src/plugins/plugin_creator.inc"
#include "src/tools/preview.inc"
#include "src/runtime/portable.inc"
#include "src/plugins/permissions.inc"
#include "src/plugins/isolated.inc"
#include "src/runtime/update.inc"
#include "src/cli/local_web.inc"
#include "src/cli/settings_tui.inc"
#include "src/runtime/session_lock.inc"
#include "src/cli/busy_input.inc"
#include "src/agent/group.inc"
#include "src/agent/flow.inc"
#include "src/agent/executor.inc"
#include "src/agent/turn.inc"
#include "src/cli/bootstrap.inc"
#include "src/cli/session.inc"
#include "src/cli/dispatch.inc"
