#pragma once
#include <cstddef>
#include <functional>
#if !defined(_WIN32)
#include <signal.h>
#include <termios.h>
#include <unistd.h>
inline volatile sig_atomic_t tui_interrupt_requested = 0;
#endif
inline std::function<bool(const char *, std::size_t)> busy_input;
class TerminalInputScope {

#if !defined(_WIN32)
  termios saved{};
  bool raw = false;
#endif

public:
  explicit TerminalInputScope(bool watch) {
#if !defined(_WIN32)
    if (watch && isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &saved) == 0) {
      auto mode = saved;
      mode.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
      mode.c_iflag &= static_cast<tcflag_t>(~(ICRNL | IXON));
      mode.c_cc[VMIN] = 0;
      mode.c_cc[VTIME] = 0;
      raw = tcsetattr(STDIN_FILENO, TCSANOW, &mode) == 0;
    }
#endif
  }

  TerminalInputScope(const TerminalInputScope &) = delete;
  TerminalInputScope &operator=(const TerminalInputScope &) = delete;

  ~TerminalInputScope() {
#if !defined(_WIN32)
    if (raw)
      tcsetattr(STDIN_FILENO, TCSANOW, &saved);
#endif
  }

#if !defined(_WIN32)
  bool active() const { return raw; }
#endif
};
