// All workspace path components are opened without following links on POSIX.
struct Workspace {
  fs::path root;
  explicit Workspace(fs::path p) : root(fs::canonical(p)) {}
  static bool blocked(const fs::path &p) {
    for (const auto &part : p) {
      auto name = part.generic_u8string();
      for (char &c : name)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (name == "..")
        return true;
#if defined(_WIN32)
      if (name.find(':') != std::string::npos)
        return true;
      while (!name.empty() && (name.back() == '.' || name.back() == ' '))
        name.pop_back();
#endif
      if (name == ".git" || name == ".codex_cpp" || name == ".codex-cpp")
        return true;
    }
    return false;
  }
#if !defined(_WIN32)
  int open_file(const std::string &name, int mode, bool internal = false, std::string* leaf = nullptr) {
    fs::path relative(name);
    require(!relative.empty() && !relative.is_absolute() &&
                (internal || (!blocked(relative) && !sensitive_path(root / relative))),
            "Workspace path denied");
    int fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    require(fd >= 0, "Cannot open workspace");
    std::vector<std::string> parts;
    for (const auto &p : relative)
      parts.push_back(p.u8string());
    for (size_t i = 0; i < parts.size(); ++i) {
      if (parts[i] == ".." || parts[i] == "." || parts[i].empty()) {
        ::close(fd);
        throw std::runtime_error("Workspace path denied");
      }
      if (leaf && i + 1 == parts.size()) {
        *leaf = parts[i];
        return fd;
      }
      int next = ::openat(fd, parts[i].c_str(),
                          i + 1 == parts.size() ? mode | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC
                                                : O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      ::close(fd);
      fd = next;
      if (fd < 0)
        throw std::runtime_error("Missing or linked workspace file");
    }
    return fd;
  }
#endif
#if defined(_WIN32)
  HANDLE checked_handle(const std::string &name, DWORD access, DWORD share, bool internal = false,
                        bool large = false) {
    auto relative = fs::u8path(name);
    require(!relative.empty() && !relative.is_absolute() && !relative.has_root_name() &&
                (internal || (!blocked(relative) && !sensitive_path(root / relative))),
            "Workspace path denied");
    for (const auto &part : relative)
      require(part != "..", "Workspace path denied");
    HANDLE folder = CreateFileW(
        root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(folder != INVALID_HANDLE_VALUE, "Cannot open workspace");
    std::vector<wchar_t> root_name(32768);
    DWORD root_length = GetFinalPathNameByHandleW(folder, root_name.data(),
                                                  static_cast<DWORD>(root_name.size()), FILE_NAME_NORMALIZED);
    CloseHandle(folder);
    require(root_length && root_length < root_name.size(), "Cannot inspect workspace");
    HANDLE file = CreateFileW((root / relative).c_str(), access, share, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(file != INVALID_HANDLE_VALUE, "Cannot open workspace file");
    BY_HANDLE_FILE_INFORMATION info{};
    std::vector<wchar_t> file_name(32768);
    DWORD file_length = GetFinalPathNameByHandleW(file, file_name.data(),
                                                  static_cast<DWORD>(file_name.size()), FILE_NAME_NORMALIZED);
    std::wstring prefix(root_name.data(), root_length),
        target(file_name.data(), file_length < file_name.size() ? file_length : 0);
    for (auto &c : prefix)
      c = std::towlower(c);
    for (auto &c : target)
      c = std::towlower(c);
    while (!prefix.empty() && prefix.back() == L'\\')
      prefix.pop_back();
    prefix += L'\\';
    bool good = file_length && file_length < file_name.size() && target.rfind(prefix, 0) == 0 &&
                GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                info.nNumberOfLinks == 1 &&
                (large || (info.nFileSizeHigh == 0 && info.nFileSizeLow <= 16 * 1024 * 1024));
    if (!good) {
      CloseHandle(file);
      throw std::runtime_error("Linked, external or oversized workspace file denied");
    }
    return file;
  }
#endif
  std::string read(const std::string &name, bool internal = false) {
#if defined(_WIN32)
    HANDLE handle = checked_handle(name, GENERIC_READ, FILE_SHARE_READ, internal);
    DWORD size = GetFileSize(handle, nullptr), n = 0;
    std::string output(size, '\0');
    bool good = ReadFile(handle, output.data(), size, &n, nullptr) && n == size;
    CloseHandle(handle);
    require(good, "Cannot read workspace file");
    return output;
#else
    int fd = open_file(name, O_RDONLY, internal);
    struct stat st{};
    if (::fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size > 16 * 1024 * 1024) {
      ::close(fd);
      throw std::runtime_error("Not a regular, private-sized file");
    }
    std::string out;
    char bytes[8192];
    while (true) {
      auto n = ::read(fd, bytes, sizeof bytes);
      if (n < 0) {
        ::close(fd);
        throw std::runtime_error("Cannot read file");
      }
      if (!n)
        break;
      out.append(bytes, static_cast<size_t>(n));
      if (out.size() > 16 * 1024 * 1024) {
        ::close(fd);
        throw std::runtime_error("File exceeds limit");
      }
    }
    ::close(fd);
    return out;
#endif
  }
  std::string untracked_image(const std::string &name) {
    auto relative = fs::u8path(name);
    require(!relative.empty() && !relative.is_absolute() && !relative.has_root_name() && !blocked(relative),
            "Untracked path denied");
#if !defined(_WIN32)
    int parent = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    require(parent >= 0, "Cannot inspect workspace");
    std::vector<std::string> parts;
    for (const auto &part : relative)
      parts.push_back(part.u8string());
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
      int next = ::openat(parent, parts[i].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      ::close(parent);
      parent = next;
      require(parent >= 0, "Linked untracked parent denied");
    }
    struct stat info{};
    if (::fstatat(parent, parts.back().c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
      ::close(parent);
      throw std::runtime_error("Cannot inspect untracked file");
    }
    std::string kind = std::to_string(info.st_mode) + ":";
    if (S_ISLNK(info.st_mode)) {
      char target[16385];
      auto n = ::readlinkat(parent, parts.back().c_str(), target, sizeof target);
      ::close(parent);
      require(n >= 0 && static_cast<size_t>(n) < sizeof target, "Cannot review symlink target");
      return kind + std::string(target, static_cast<size_t>(n));
    }
    ::close(parent);
    require(S_ISREG(info.st_mode) && info.st_nlink == 1, "Untracked file cannot be safely reviewed");
    return kind + read(name);
#else
    return std::to_string(static_cast<unsigned>(fs::status(root / relative).permissions())) + ":" +
           read(name);
#endif
  }
  J files() {
    std::vector<J> names;
    size_t visited = 0;
#if !defined(_WIN32)
    int root_fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    require(root_fd >= 0, "Cannot open workspace");
    std::function<void(int, const std::string &, int)> visit = [&](int fd, const std::string &prefix,
                                                                   int depth) {
      DIR *dir = fdopendir(fd);
      if (!dir) {
        ::close(fd);
        return;
      }
      std::vector<std::string> entries;
      while (auto entry = readdir(dir)) {
        std::string name = entry->d_name;
        if (name != "." && name != "..")
          entries.push_back(name);
      }
      std::sort(entries.begin(), entries.end());
      for (auto &name : entries) {
        if (++visited > 10000 || names.size() >= 5000)
          break;
        auto relative = prefix + name;
        if (blocked(fs::path(relative)) || sensitive_path(root / fs::u8path(relative)))
          continue;
        struct stat info{};
        if (fstatat(dirfd(dir), name.c_str(), &info, AT_SYMLINK_NOFOLLOW))
          continue;
        if (S_ISDIR(info.st_mode) && depth < 64) {
          int child = openat(dirfd(dir), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
          if (child >= 0)
            visit(child, relative + "/", depth + 1);
        } else if (S_ISREG(info.st_mode) && info.st_nlink == 1)
          names.push_back(str(relative));
      }
      closedir(dir);
    };
    visit(root_fd, "", 0);
#else
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
      if (++visited > 10000 || names.size() >= 5000)
        break;
      auto rel = it->path().lexically_relative(root);
      auto status = it->symlink_status(ec);
      if (ec)
        break;
      auto attributes = GetFileAttributesW(it->path().c_str());
      if (fs::is_symlink(status) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) || blocked(rel) ||
          sensitive_path(it->path()) || it.depth() > 64) {
        it.disable_recursion_pending();
        continue;
      }
      if (fs::is_regular_file(status) && fs::hard_link_count(it->path(), ec) == 1)
        names.push_back(str(rel.generic_u8string()));
    }
#endif
    return obj({{"files", arr(names)}});
  }

  J write(const std::string &path, const std::string &data, const std::string &version) {
    require(data.size() <= 1024 * 1024 && data.find('\0') == std::string::npos && valid_utf8(data),
            "Editor accepts text up to 1 MiB");
#if defined(_WIN32)
    HANDLE handle = checked_handle(path, GENERIC_READ | GENERIC_WRITE, 0);
    require(handle != INVALID_HANDLE_VALUE, "File busy or unavailable");
    BY_HANDLE_FILE_INFORMATION info{};
    bool good = GetFileInformationByHandle(handle, &info) &&
                !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && info.nNumberOfLinks == 1;
    DWORD n = 0;
    std::string before(static_cast<size_t>(GetFileSize(handle, nullptr)), '\0');
    good = good && ReadFile(handle, before.data(), static_cast<DWORD>(before.size()), &n, nullptr) &&
           digest(before) == version;
    SetFilePointer(handle, 0, nullptr, FILE_BEGIN);
    good = good && WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &n, nullptr) &&
           n == data.size() && SetEndOfFile(handle);
    CloseHandle(handle);
    require(good, "Editor save refused");
#else
    struct Descriptor {
      int fd;
      ~Descriptor() { if (fd >= 0) ::close(fd); }
    };
    std::string leaf;
    Descriptor directory{open_file(path, O_RDWR, false, &leaf)};
    Descriptor current{::openat(directory.fd, leaf.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    auto matches = [&](struct stat &info) {
      if (::fstat(current.fd, &info) != 0 || !S_ISREG(info.st_mode) ||
          info.st_nlink != 1 || info.st_size < 0 || info.st_size > 1024 * 1024)
        return false;
      std::string contents(static_cast<size_t>(info.st_size), '\0');
      size_t offset = 0;
      while (offset < contents.size()) {
        auto count = ::pread(current.fd, contents.data() + offset, contents.size() - offset, offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        offset += static_cast<size_t>(count);
      }
      char extra;
      return ::pread(current.fd, &extra, 1, offset) == 0 && digest(contents) == version;
    };
    struct stat original{};
    require(matches(original), "File changed; reload before saving");
    const std::string staged_name = ".codex-editor-" + entropy();
    Descriptor staged{::openat(directory.fd, staged_name.c_str(),
                               O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
    require(staged.fd >= 0, "Cannot stage editor save");
    struct RemoveStaged {
      int directory;
      const std::string &name;
      bool armed = true;
      ~RemoveStaged() { if (armed) ::unlinkat(directory, name.c_str(), 0); }
    } cleanup{directory.fd, staged_name};
    size_t offset = 0;
    while (offset < data.size()) {
      auto count = ::write(staged.fd, data.data() + offset, data.size() - offset);
      if (count < 0 && errno == EINTR) continue;
      require(count > 0, "Cannot write staged editor save");
      offset += static_cast<size_t>(count);
    }
    require(::fchmod(staged.fd, original.st_mode & 0777) == 0 && ::fsync(staged.fd) == 0,
            "Cannot sync staged editor save");
    struct stat latest{}, named{};
    require(matches(latest) &&
                ::fstatat(directory.fd, leaf.c_str(), &named, AT_SYMLINK_NOFOLLOW) == 0 &&
                named.st_nlink == 1 && named.st_dev == latest.st_dev && named.st_ino == latest.st_ino,
            "File changed; reload before saving");
    require(::renameat(directory.fd, staged_name.c_str(), directory.fd, leaf.c_str()) == 0,
            "Cannot replace editor file");
    cleanup.armed = false;
#endif
    return obj({{"saved", boolean(true)}, {"version", str(digest(data))}});
  }
};
