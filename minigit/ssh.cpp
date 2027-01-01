#include "ssh.h"
#include "repository.h"

#include <algorithm>
#include <utility>

#include <charconv>
#include <chrono>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <thread>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace minigit {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto timeout = std::chrono::seconds(120);
constexpr std::size_t advertisement_limit = 4 * 1024 * 1024;
constexpr std::size_t transfer_limit = 256 * 1024 * 1024 + 65536;
constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

struct Destination {
  std::string user_host, path, port = "22";
};

bool token(std::string_view value, std::string_view extras) {
  if (value.empty() || letters.find(value.front()) == letters.npos) return false;
  return value.find_first_not_of(std::string(letters) + std::string(extras)) == value.npos;
}

Destination destination(std::string_view url) {
  if (url.size() > 8192 || url.substr(0, 6) != "ssh://") throw Error("Invalid Git SSH URL");
  url.remove_prefix(6);
  const auto end = url.find('/');
  if (end == url.npos) throw Error("Missing Git SSH path");
  const auto authority = url.substr(0, end);
  const auto at = authority.find('@');
  if (at != authority.npos && !token(authority.substr(0, at), "_.-")) throw Error("Invalid Git SSH user");
  const auto host_start = at == authority.npos ? 0 : at + 1;
  auto host = authority.substr(host_start);
  Destination result;
  const auto colon = host.find(':');
  if (colon != host.npos) {
    const auto value = host.substr(colon + 1);
    unsigned port = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), port);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !port || port > 65535)
      throw Error("Invalid Git SSH port");
    result.port = std::to_string(port);
    host = host.substr(0, colon);
  }
  if (!token(host, ".-")) throw Error("Invalid Git SSH host");
  result.user_host = std::string(authority.substr(0, host_start)) + std::string(host);
  result.path = url.substr(end);
  auto path = url.substr(end + 1);
  while (true) {
    const auto slash = path.find('/');
    const auto component = path.substr(0, slash);
    if (component.empty() || component == "." || component == ".." ||
        component.find_first_not_of(std::string(letters) + "_.-") != component.npos)
      throw Error("Invalid Git SSH path component");
    if (slash == path.npos) break;
    path.remove_prefix(slash + 1);
  }
  return result;
}

#ifndef _WIN32
struct Fd {
  int value = -1;
  ~Fd() { if (value >= 0) ::close(value); }
};

#else
struct Handle {
  HANDLE value = nullptr;
  Handle() = default;
  Handle(const Handle &) = delete;
  void close() {
    if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
    value = nullptr;
  }
  ~Handle() { close(); }
};
#endif
} // namespace

struct Ssh::Session {
#ifndef _WIN32
  Fd stream;
  pid_t pid = -1;
#endif
  bool advertised = false, completed = false;
  std::string trailing;
  const Clock::time_point deadline = Clock::now() + timeout;

#ifdef _WIN32
#include "windows_ssh.inc"
#else
  Session(const Destination &target, const std::string &service) {
    int sockets[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) throw Error("Cannot create Git SSH stream");
    Fd left{sockets[0]}, right{sockets[1]}, child;
    stream.value = ::fcntl(left.value, F_DUPFD_CLOEXEC, 3);
    child.value = ::fcntl(right.value, F_DUPFD_CLOEXEC, 3);
    if (stream.value < 0 || child.value < 0 ||
        ::fcntl(stream.value, F_SETFL, O_NONBLOCK) < 0)
      throw Error("Cannot configure Git SSH stream");
#ifdef SO_NOSIGPIPE
    int yes = 1;
    if (::setsockopt(stream.value, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes) != 0)
      throw Error("Cannot configure Git SSH socket");
#endif
    posix_spawn_file_actions_t files;
    if (posix_spawn_file_actions_init(&files) != 0) throw Error("Cannot initialize Git SSH process");
    struct Cleanup {
      posix_spawn_file_actions_t &files;
      ~Cleanup() { posix_spawn_file_actions_destroy(&files); }
    } cleanup{files};
    if (posix_spawn_file_actions_addclose(&files, left.value) ||
        posix_spawn_file_actions_addclose(&files, right.value) ||
        posix_spawn_file_actions_adddup2(&files, child.value, STDIN_FILENO) ||
        posix_spawn_file_actions_adddup2(&files, child.value, STDOUT_FILENO) ||
        posix_spawn_file_actions_addopen(&files, STDERR_FILENO, "/dev/null", O_WRONLY, 0))
      throw Error("Cannot configure Git SSH process");
    std::vector<std::string> args = {"ssh", "-F", "/dev/null", "-T", "-oBatchMode=yes",
      "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes", "-oConnectTimeout=20",
      "-p", target.port, "--", target.user_host, service, target.path};
    std::vector<char *> argv;
    for (auto &arg : args) argv.push_back(arg.data());
    argv.push_back(nullptr);
    if (posix_spawnp(&pid, "ssh", &files, nullptr, argv.data(), environ) != 0) {
      pid = -1;
      throw Error("Cannot launch OpenSSH for Git remote");
    }
  }

  ~Session() {
    if (pid > 0) {
      ::kill(pid, SIGKILL);
      while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }

  void wait(short events) const {
    while (true) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
      if (left.count() <= 0) throw Error("Git SSH transfer timed out");
      pollfd fd{stream.value, events, 0};
      const auto ready = ::poll(&fd, 1, static_cast<int>(left.count()));
      if (ready > 0) return;
      if (ready < 0 && errno != EINTR) throw Error("Git SSH polling failed");
    }
  }

  bool receive(std::string &out, std::size_t limit) const {
    char buffer[16384];
    const auto count = ::recv(stream.value, buffer, sizeof buffer, 0);
    if (count == 0) return false;
    if (count < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return true;
      throw Error("Git SSH read failed");
    }
    if (static_cast<std::size_t>(count) > limit - out.size()) throw Error("Git SSH output exceeds its limit");
    out.append(buffer, static_cast<std::size_t>(count));
    return true;
  }

  bool read_advertisement(std::string &result) {
    wait(POLLIN);
    return receive(result, advertisement_limit);
  }
#endif
  std::string advertise(const std::string &service) {
    std::string result;
    std::size_t position = 0;
    while (true) {
      if (result.size() - position >= 4) {
        const auto start = result.data() + position;
        unsigned length = 0;
        const auto parsed = std::from_chars(start, start + 4, length, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != start + 4 || (length && length < 4) || length > 65520)
          throw Error("Invalid Git SSH advertisement packet");
        if (length == 0) {
          position += 4;
          trailing = result.substr(position);
          result.resize(position);
          break;
        }
        if (length <= result.size() - position) {
          position += length;
          continue;
        }
      }
      if (!read_advertisement(result)) throw Error("Git SSH service returned no complete advertisement");
    }
    advertised = true;
    return (service == "git-upload-pack" ? "001e# service=git-upload-pack\n0000" :
                                           "001f# service=git-receive-pack\n0000") + result;
  }

  std::string exchange(std::string_view body) {
    if (body.size() > transfer_limit) throw Error("Git SSH request exceeds its limit");
    std::string out = std::move(trailing);
#ifdef _WIN32
    exchange_windows(body, out);
#else
    bool write_closed = false;
    while (true) {
      if (body.empty() && !write_closed) {
        ::shutdown(stream.value, SHUT_WR);
        write_closed = true;
      }
      wait(POLLIN | (body.empty() ? 0 : POLLOUT));
      if (!receive(out, transfer_limit)) break;
      if (!body.empty()) {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        const auto sent = ::send(stream.value, body.data(), std::min<std::size_t>(body.size(), 65536), flags);
        if (sent > 0) body.remove_prefix(static_cast<std::size_t>(sent));
        else if (sent < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
          throw Error("Git SSH write failed");
      }
    }
    int status = 0;
    while (true) {
      const auto result = ::waitpid(pid, &status, WNOHANG);
      if (result == pid) break;
      if (result < 0 && errno != EINTR) throw Error("Cannot wait for Git SSH process");
      if (Clock::now() >= deadline) throw Error("Git SSH transfer timed out");
      ::poll(nullptr, 0, 10);
    }
    pid = -1;
    completed = true;
    if (!body.empty() || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
      throw Error("Git SSH service failed");
#endif
    return out;
  }
};

Ssh::Ssh(std::string address, bool push)
    : url(std::move(address)), service(push ? "git-receive-pack" : "git-upload-pack") {
  session_ = std::make_unique<Session>(destination(url), service);
}
Ssh::~Ssh() = default;
std::string Ssh::request(const std::string *body) const {
  if (!session_ || session_->completed || session_->advertised != (body != nullptr))
    throw Error("Invalid Git SSH request sequence");
  try {
    return body ? session_->exchange(*body) : session_->advertise(service);
  } catch (...) {
    session_.reset();
    throw;
  }
}
} // namespace minigit
