static fs::path temp_path_in(const fs::path &dir, const char *stem) {
  for (int attempt = 0; attempt < 10; ++attempt) {
    fs::path p = dir / (std::string(stem) + "-" + random_id("tmp"));
#if !defined(_WIN32)
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd >= 0) {
      close(fd);
      return p;
    }
    if (errno != EEXIST)
      throw std::system_error(errno, std::generic_category(), "Cannot create temporary file");
#else
    HANDLE file = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      CloseHandle(file);
      return p;
    }
    const auto error = GetLastError();
    if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
      throw std::system_error(error, std::system_category(), "Cannot create temporary file");
#endif
  }
  throw std::runtime_error("Cannot reserve a unique temporary file");
}
static fs::path temp_path(const char *stem) {
  if (execution.workspace.empty())
    execution.initialize(fs::current_path());
  return temp_path_in(execution.private_dir, stem);
}
struct TemporaryFile {
  fs::path path;
  explicit TemporaryFile(fs::path p) : path(std::move(p)) {}
  TemporaryFile(const TemporaryFile &) = delete;
  TemporaryFile &operator=(const TemporaryFile &) = delete;
  ~TemporaryFile() {
    if (!path.empty()) {
      std::error_code ignored;
      fs::remove(path, ignored);
    }
  }
};
static std::string now_iso8601() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const std::time_t t = system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  std::ostringstream o;
  o << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
  return o.str();
}
static std::string random_id(const char *prefix) {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  std::ostringstream o;
  o << prefix << '-' << std::hex << rng() << rng();
  return o.str();
}
