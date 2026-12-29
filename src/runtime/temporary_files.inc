static fs::path temp_path_in(const fs::path &dir, const char *stem) {
  for (int attempt = 0; attempt < 10; ++attempt) {
    fs::path p = dir / (std::string(stem) + "-" + random_id("tmp"));
#if !defined(_WIN32)
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
      close(fd);
      return p;
    }
#else
    std::ofstream f(p, std::ios::binary | std::ios::app);
    if (f)
      return p;
#endif
  }
  return dir / (std::string(stem) + "-" + random_id("fallback"));
}
static fs::path temp_path(const char *stem) {
  if (execution.workspace.empty())
    execution.initialize(fs::current_path());
  return temp_path_in(execution.private_dir, stem);
}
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