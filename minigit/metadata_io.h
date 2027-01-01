#pragma once
#include "repository.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace minigit::metadata_io {
namespace fs = std::filesystem;
#ifdef _WIN32
inline fs::path component(const std::string &name) {
  if (name.empty() || name.find_first_of("\\/:*?\"<>|") != name.npos ||
      name.find('\0') != name.npos || name.back() == '.' || name.back() == ' ')
    throw Error("Invalid Windows metadata path");
  auto stem = name.substr(0, name.find('.'));
  while (!stem.empty() && stem.back() == ' ')
    stem.pop_back();
  for (auto &letter : stem)
    if (letter >= 'a' && letter <= 'z')
      letter -= 'a' - 'A';
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
      ((stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) &&
       stem.size() == 4 && stem.back() >= '1' && stem.back() <= '9'))
    throw Error("Invalid Windows metadata path");
  return fs::u8path(name);
}

// Keep directory handles open without delete sharing while publishing metadata.
class Directory {
  HANDLE handle = INVALID_HANDLE_VALUE;
  void pin() {
    handle = CreateFileW(
        path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandle(handle, &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
      if (handle != INVALID_HANDLE_VALUE)
        CloseHandle(handle);
      throw Error("Expected a real Windows metadata directory");
    }
  }

public:
  const fs::path path;
  explicit Directory(const fs::path &root) : path(fs::absolute(root)) { pin(); }
  Directory(const Directory &base, const std::string &name, bool create = false)
      : path(base.path / component(name)) {
    if (create && !CreateDirectoryW(path.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS)
      throw Error("Cannot create metadata directory");
    pin();
  }
  Directory(const Directory &) = delete;
  ~Directory() { CloseHandle(handle); }
};

class Lock {
  fs::path target, lock;
  HANDLE handle;

public:
  Lock(const Directory &parent, const std::string &name)
      : target(parent.path / component(name)),
        lock(target.wstring() + L".lock"),
        handle(CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, nullptr)) {
    if (handle == INVALID_HANDLE_VALUE)
      throw Error("Cannot acquire " + name + ".lock");
  }
  Lock(const Lock &) = delete;
  ~Lock() {
    if (handle != INVALID_HANDLE_VALUE)
      CloseHandle(handle);
    if (!lock.empty())
      DeleteFileW(lock.c_str());
  }
  void prepare(std::string_view data) {
    while (!data.empty()) {
      DWORD written = 0;
      auto chunk =
          static_cast<DWORD>(data.size() > 1048576 ? 1048576 : data.size());
      if (!WriteFile(handle, data.data(), chunk, &written, nullptr) || !written)
        throw Error("Cannot write Git metadata");
      data.remove_prefix(written);
    }
    if (!FlushFileBuffers(handle))
      throw Error("Cannot flush Git metadata");
    if (!CloseHandle(handle))
      throw Error("Cannot close Git metadata");
    handle = INVALID_HANDLE_VALUE;
  }
  void install(bool replace = true) {
    if (!MoveFileExW(lock.c_str(), target.c_str(),
                     MOVEFILE_WRITE_THROUGH |
                         (replace ? MOVEFILE_REPLACE_EXISTING : 0)))
      throw Error("Cannot publish " + target.u8string());
    lock.clear();
  }
  void publish(std::string_view data, bool replace = true) {
    prepare(data);
    install(replace);
  }
};
#else
// Pin each metadata directory so a linked parent cannot redirect a write.
class Directory {
public:
  int fd;
  explicit Directory(const fs::path &root)
      : fd(open(root.c_str(),
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
    if (fd < 0)
      throw Error("Cannot open directory");
  }
  Directory(const Directory &base, const std::string &name, bool create = false)
      : fd(-1) {
    if (name.empty() || name == "." || name == ".." ||
        name.find('/') != name.npos)
      throw Error("Invalid directory component");
    if (create && mkdirat(base.fd, name.c_str(), 0777) < 0 && errno != EEXIST)
      throw Error("Cannot create directory");
    fd = openat(base.fd, name.c_str(),
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
      throw Error("Cannot open metadata directory");
  }
  Directory(const Directory &) = delete;
  ~Directory() { close(fd); }
};

class Lock {
  const Directory &dir;
  std::string target, lock;
  int fd;

public:
  Lock(const Directory &parent, std::string name)
      : dir(parent), target(std::move(name)), lock(target + ".lock"),
        fd(openat(dir.fd, lock.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                  0666)) {
    if (fd < 0)
      throw Error("Cannot acquire " + lock);
  }
  Lock(const Lock &) = delete;
  ~Lock() {
    if (fd >= 0)
      close(fd);
    if (!lock.empty())
      unlinkat(dir.fd, lock.c_str(), 0);
  }
  void prepare(std::string_view data) {
    while (!data.empty()) {
      const auto n = write(fd, data.data(), data.size());
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        throw Error("Cannot write " + target);
      data.remove_prefix(n);
    }
    if (fsync(fd) < 0)
      throw Error("Cannot flush " + target);
    const int result = close(fd);
    fd = -1;
    if (result < 0)
      throw Error("Cannot close " + target);
  }
  void install(bool replace = true) {
    if (!replace) {
      if (linkat(dir.fd, lock.c_str(), dir.fd, target.c_str(), 0) < 0)
        throw Error("Cannot create " + target);
    } else {
      if (renameat(dir.fd, lock.c_str(), dir.fd, target.c_str()) < 0)
        throw Error("Cannot replace " + target);
      lock.clear();
    }
  }
  void publish(std::string_view data, bool replace = true) {
    prepare(data);
    install(replace);
  }
};

#endif
} // namespace minigit::metadata_io
