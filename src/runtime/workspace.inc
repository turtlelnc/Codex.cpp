static bool sensitive_path(const fs::path &path) {
  const auto home = fs::path(getenv_or("HOME", getenv_or("USERPROFILE")));
  std::vector<fs::path> denied = {execution.private_dir,
                                  home / ".ssh",
                                  home / ".aws",
                                  home / ".codex/auth.json",
                                  home / "Library/Keychains",
                                  fs::path(getenv_or("CODEX_CPP_HOME", (home / ".codex-cpp").string())) /
                                      "auth.json"};
  denied.insert(denied.end(), process_protected_paths.begin(), process_protected_paths.end());
  for (const auto &base : denied)
    if (!base.empty() && within_root(base, path))
      return true;
  return false;
}
// A path-only sandbox can permit writes through a hardlink in the workspace
// whose other name lives outside it. Count all names of each inode in the
// workspace and fail closed when its link count exceeds the names we can see.
static std::optional<std::string> external_hardlink_risk(const fs::path &root) {
  std::error_code ec;
  if (!fs::is_directory(root, ec))
    return "cannot inspect workspace";
#if defined(_WIN32)
  for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
    auto status = it->symlink_status(ec);
    if (ec)
      break;
    if (fs::is_regular_file(status) && fs::hard_link_count(it->path(), ec) > 1)
      return "hardlinked file: " + it->path().string();
  }
#else
  struct LinkGroup {
    std::uintmax_t seen = 0, links = 0;
    fs::path example;
  };
  std::map<std::pair<std::uintmax_t, std::uintmax_t>, LinkGroup> groups;
  for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
    auto status = it->symlink_status(ec);
    if (ec)
      break;
    if (!fs::is_regular_file(status))
      continue; // do not follow symlinks
    struct stat st{};
    if (::stat(it->path().c_str(), &st) != 0)
      return "cannot inspect file: " + it->path().string();
    if (st.st_nlink <= 1)
      continue;
    auto &group = groups[{static_cast<std::uintmax_t>(st.st_dev), static_cast<std::uintmax_t>(st.st_ino)}];
    ++group.seen;
    group.links = static_cast<std::uintmax_t>(st.st_nlink);
    if (group.example.empty())
      group.example = it->path();
  }
  if (!ec)
    for (const auto &[_, group] : groups)
      if (group.seen < group.links)
        return "external hardlink alias: " + group.example.string();
#endif
  if (ec)
    return "cannot completely inspect workspace: " + ec.message();
  return {};
}
