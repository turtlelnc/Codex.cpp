static bool write_session_name(const Session &s, const std::string &name, std::string &err) {
  std::ofstream meta(s.meta_path, std::ios::binary | std::ios::trunc);
  if (!meta) {
    err = "cannot update session metadata";
    return false;
  }
  meta << "{\"id\":\"" << json_escape(s.id) << "\",\"updated_at\":\"" << json_escape(now_iso8601())
       << "\",\"cwd\":\"" << json_escape(s.root.string()) << "\",\"name\":\"" << json_escape(name) << "\"}\n";
  return true;
}
static std::vector<fs::path> session_artifacts(const Session &s) {
  std::vector<fs::path> paths{s.events_path, s.transcript_path, s.items_path, s.meta_path,
                              s.dir / (s.id + ".official-id")};
  const auto prefix = s.id + ".flow-";
  for (const auto &entry : fs::directory_iterator(s.dir)) {
    const auto name = entry.path().filename().u8string();
    if (name.rfind(prefix, 0) == 0 && name.size() == prefix.size() + 21 &&
        name.substr(name.size()-5) == ".json" &&
        name.substr(prefix.size(),16).find_first_not_of("0123456789abcdef")==std::string::npos)
      paths.push_back(entry.path());
  }
  return paths;
}
static bool archive_session_files(const Session &s, std::string &err) {
  const fs::path archive = project_state_root(s.root) / "archived_sessions";
  std::error_code ec;
  fs::create_directories(archive, ec);
  if (ec) {
    err = "cannot create archive directory: " + ec.message();
    return false;
  }
  for (const fs::path &src : session_artifacts(s)) {
    if (!fs::exists(src, ec))
      continue;
    fs::rename(src, archive / src.filename(), ec);
    if (ec) {
      err = "cannot archive " + src.filename().string() + ": " + ec.message();
      return false;
    }
  }
  return true;
}
static bool delete_session_files(const Session &s, std::string &err) {
  std::error_code ec;
  for (const fs::path &src : session_artifacts(s)) {
    if (fs::exists(src, ec) && !fs::remove(src, ec)) {
      err = "cannot delete " + src.filename().string();
      return false;
    }
    if (ec) {
      err = "cannot delete " + src.filename().string() + ": " + ec.message();
      return false;
    }
  }
  return true;
}
static std::string clipboard_copy(const std::string &text) {
  const fs::path tmp = temp_path("codex-cpp-clipboard");
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f)
      return "cannot create clipboard temp file";
    f << text;
  }
#if defined(_WIN32)
  const std::string cmd = "type " + shell_quote(tmp.string()) + " | clip";
#elif defined(__APPLE__)
  const std::string cmd = "pbcopy < " + shell_quote(tmp.string());
#else
  const std::string cmd = "(command -v wl-copy >/dev/null 2>&1 && wl-copy < " + shell_quote(tmp.string()) +
                          ") || (command -v xclip >/dev/null 2>&1 && xclip -selection clipboard < " +
                          shell_quote(tmp.string()) + ")";
#endif
  ProcessPolicy clipboard_policy;
  clipboard_policy.role = ProcessRole::Clipboard;
  CommandResult r = run_capture(cmd, 4096, clipboard_policy);
  std::error_code ec;
  fs::remove(tmp, ec);
  return r.exit_code == 0 ? std::string() : "clipboard command failed";
}
struct CodeBlock {
  std::string lang, text;
};
static std::vector<CodeBlock> extract_code_blocks(const std::string &markdown) {
  std::vector<CodeBlock> blocks;
  std::istringstream in(markdown);
  std::string line;
  bool open = false;
  CodeBlock current;
  while (std::getline(in, line)) {
    const std::string t = trim(line);
    if (t.rfind("```", 0) == 0 || t.rfind("~~~", 0) == 0) {
      if (open) {
        blocks.push_back(current);
        open = false;
      } else {
        open = true;
        current = CodeBlock{};
        current.lang = trim(t.substr(3));
      }
      continue;
    }
    if (open) {
      current.text += line;
      current.text += '\n';
    }
  }
  if (open)
    blocks.push_back(current);
  return blocks;
}
