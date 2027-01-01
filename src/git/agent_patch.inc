// Included inside agent_git. Validate every delta before staging any writes.
#if !defined(_WIN32)
struct PatchEdit {
  std::string source, destination, result;
  fs::perms permissions = fs::perms::owner_read | fs::perms::owner_write |
                          fs::perms::group_read | fs::perms::others_read;
};

std::vector<std::string_view> patch_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  while (!text.empty()) {
    const auto end = text.find('\n');
    const auto size = end == text.npos ? text.size() : end + 1;
    lines.push_back(text.substr(0, size));
    text.remove_prefix(size);
  }
  return lines;
}

std::string_view patch_header(std::string_view line) {
  if (!line.empty() && line.back() == '\n')
    line.remove_suffix(1);
  if (!line.empty() && line.back() == '\r')
    line.remove_suffix(1);
  return line;
}

std::string patch_path(std::string_view value, std::string_view prefix) {
  std::string decoded;
  if (!value.empty() && value.front() == '"') {
    require(value.size() >= 2 && value.back() == '"', "Malformed quoted path");
    for (std::size_t i = 1; i + 1 < value.size(); ++i) {
      char c = value[i];
      if (c == '\\') {
        require(++i + 1 < value.size(), "Malformed quoted path");
        c = value[i];
        if (c >= '0' && c <= '3') {
          require(i + 3 < value.size() && value[i+1] >= '0' && value[i+1] <= '7' &&
                    value[i+2] >= '0' && value[i+2] <= '7', "Malformed quoted path");
          const auto octet = ((c-'0') << 6) + ((value[i+1]-'0') << 3) + (value[i+2]-'0');
          c = static_cast<char>(octet);
          i += 2;
        } else {
          require(c == '"' || c == '\\' || c == 't' || c == 'n' || c == 'r',
                  "Unsupported path escape");
          if (c == 't') c = '\t';
          if (c == 'n') c = '\n';
          if (c == 'r') c = '\r';
        }
      }
      decoded += c;
    }
    value = decoded;
  }
  if (value == "/dev/null")
    return {};
  require(value.substr(0, prefix.size()) == prefix && value.size() > prefix.size(),
          "Invalid patch path prefix");
  return std::string(value.substr(prefix.size()));
}

std::pair<std::size_t, std::size_t> patch_range(std::string_view &header, char sign) {
  require(!header.empty() && header.front() == sign, "Expected numbered hunk range");
  header.remove_prefix(1);
  auto number = [&] {
    std::size_t value = 0, length = 0;
    while (!header.empty() && header.front() >= '0' && header.front() <= '9') {
      require(++length <= 8, "Oversized hunk range");
      value = value * 10 + static_cast<unsigned>(header.front() - '0');
      header.remove_prefix(1);
    }
    require(length != 0, "Missing hunk range number");
    return value;
  };
  const auto start = number();
  std::size_t count = 1;
  if (!header.empty() && header.front() == ',') {
    header.remove_prefix(1);
    count = number();
  }
  require(count == 0 || start > 0, "Invalid hunk line number");
  return {start, count};
}

std::vector<PatchEdit> parse_patch(const fs::path &root, const std::string &patch) {
  const auto lines = patch_lines(patch);
  std::vector<PatchEdit> edits;
  std::set<std::string> paths;
  std::size_t i = 0, bytes = 0;
  auto line = [&] { return i < lines.size() ? patch_header(lines[i]) : std::string_view{}; };
  auto starts = [&](std::string_view prefix) { return line().substr(0, prefix.size()) == prefix; };
  while (i < lines.size()) {
    require(edits.size() < 1024, "Too many patch files");
    const auto header_line = i + 1;
    try {
      require(starts("diff --git "), "Expected diff --git file header");
      const auto names = line().substr(11);
      ++i;
      PatchEdit edit;
      bool rename_from = false, rename_to = false, file_headers = false;
      bool new_file = false, deleted_file = false;
      std::optional<fs::perms> mode;
      while (i < lines.size() && !starts("diff --git ") && !starts("@@ ")) {
        if (starts("--- ")) {
          edit.source = patch_path(line().substr(4, line().find('\t', 4) - 4), "a/");
          ++i;
          require(starts("+++ "), "Missing +++ file header");
          edit.destination = patch_path(line().substr(4, line().find('\t', 4) - 4), "b/");
          file_headers = true;
          ++i;
          break;
        }
        if (starts("rename from ")) {
          edit.source = patch_path(line().substr(12), "");
          rename_from = true;
        } else if (starts("rename to ")) {
          edit.destination = patch_path(line().substr(10), "");
          rename_to = true;
        } else if (starts("new file mode ") || starts("deleted file mode ") ||
                   starts("old mode ") || starts("new mode ")) {
          new_file |= starts("new file mode ");
          deleted_file |= starts("deleted file mode ");
          const auto value = line().substr(line().find_last_of(' ') + 1);
          require(value == "100644" || value == "100755", "Symlink/submodule patches denied");
          if (starts("new"))
            mode = value == "100755" ?
                edit.permissions | fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec :
                edit.permissions;
        } else
          require(starts("index ") || starts("similarity index "), "Unsupported patch metadata");
        ++i;
      }
      if (!file_headers && !rename_from && !rename_to && (new_file || deleted_file || mode)) {
        // Without ---/+++ lines, only a same-path delta can be identified.
        const auto split = names.size() / 2;
        require(names.size() % 2 == 1 && names[split] == ' ', "Ambiguous diff --git paths");
        const auto old = patch_path(names.substr(0, split), "a/");
        const auto next = patch_path(names.substr(split + 1), "b/");
        require(old == next, "Mismatched diff --git paths");
        if (!new_file)
          edit.source = old;
        if (!deleted_file)
          edit.destination = next;
        file_headers = true;
      }
      require((file_headers || (rename_from && rename_to)) &&
                (!edit.source.empty() || !edit.destination.empty()), "Missing patch file paths");
      require(edit.source == edit.destination || edit.source.empty() || edit.destination.empty() ||
                (rename_from && rename_to), "Rename requires explicit rename headers");
      for (const auto *path : {&edit.source, &edit.destination})
        if (!path->empty()) {
          safe_path(root, *path);
          for (auto parent = fs::u8path(*path).parent_path(); !parent.empty(); parent = parent.parent_path()) {
            auto status = fs::symlink_status(root / parent);
            require(!fs::exists(status) || fs::is_directory(status), "Patch parent is not a directory");
          }
        }
      if (!edit.source.empty())
        require(paths.insert(edit.source).second, "Overlapping patch source");
      if (!edit.destination.empty() && edit.destination != edit.source) {
        require(paths.insert(edit.destination).second, "Overlapping patch destination");
        require(!fs::exists(fs::symlink_status(root / fs::u8path(edit.destination))),
                "Patch destination already exists");
      }
      std::string original;
      if (!edit.source.empty()) {
        const auto source = root / fs::u8path(edit.source);
        const auto status = fs::symlink_status(source);
        require(fs::is_regular_file(status), "Patch source does not exist or is not a regular file");
        edit.permissions = status.permissions() & (fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all);
        require(fs::file_size(source) <= 4 * 1024 * 1024, "Patch source exceeds 4 MB");
        std::ifstream input(source, std::ios::binary);
        require(bool(input), "Cannot read patch source");
        char buffer[8192];
        do {
          input.read(buffer, sizeof buffer);
          const auto count = static_cast<std::size_t>(input.gcount());
          require(!input.bad() && count <= 4 * 1024 * 1024 - original.size(),
                  "Cannot read bounded patch source");
          original.append(buffer, count);
        } while (input);
        require(original.find('\0') == original.npos, "Binary patches denied");
      }
      if (mode)
        edit.permissions = *mode;
      const auto before = patch_lines(original);
      std::size_t position = 0, output_lines = 0, hunks = 0;
      while (starts("@@ ")) {
        ++hunks;
        auto header = line().substr(3);
        const auto [old_start, old_count] = patch_range(header, '-');
        require(!header.empty() && header.front() == ' ', "Missing new hunk range");
        header.remove_prefix(1);
        const auto [new_start, new_count] = patch_range(header, '+');
        require(header.substr(0, 3) == " @@", "Malformed numbered hunk header");
        const auto target = old_start - (old_count != 0);
        auto preflight = [&](bool valid) {
          if (!valid)
            throw std::runtime_error("Patch preflight failed for " +
                json_dump(str(bounded_text(edit.source.empty() ? edit.destination : edit.source, 240))) +
                " (hunk starts at original line " + std::to_string(old_start) +
                "): current file does not match. Re-read the file and regenerate the patch.");
        };
        preflight(target >= position && target <= before.size());
        while (position < target) {
          edit.result += before[position++];
          ++output_lines;
        }
        require(new_start - (new_count != 0) == output_lines, "Inconsistent new hunk position");
        ++i;
        std::size_t removed = 0, added = 0;
        while (removed < old_count || added < new_count) {
          require(i < lines.size() && !lines[i].empty(), "Incorrect hunk counts");
          const char action = lines[i].front();
          require(action == ' ' || action == '-' || action == '+', "Incorrect hunk counts");
          auto content = lines[i++].substr(1);
          if (starts("\\ No newline at end of file")) {
            require(!content.empty() && content.back() == '\n', "Invalid missing newline marker");
            content.remove_suffix(1);
            ++i;
          }
          if (action != '+') {
            require(++removed <= old_count, "Incorrect old hunk counts");
            preflight(position < before.size() && before[position] == content);
            ++position;
          }
          if (action != '-') {
            require(++added <= new_count, "Incorrect new hunk counts");
            edit.result.append(content);
            ++output_lines;
          }
        }
      }
      require(i == lines.size() || starts("diff --git "), "Incorrect hunk counts or unexpected text");
      require(hunks || (rename_from && rename_to) || mode || deleted_file, "Patch contains no hunks");
      while (position < before.size())
        edit.result += before[position++];
      require(!edit.destination.empty() || edit.result.empty(), "Deletion patch leaves content");
      bytes += original.size() + edit.result.size();
      require(bytes <= 32 * 1024 * 1024, "Patch exceeds total file size limit");
      edits.push_back(std::move(edit));
    } catch (const std::runtime_error &error) {
      if (std::string_view(error.what()).substr(0, 22) == "Patch preflight failed")
        throw;
      throw std::runtime_error(std::string(error.what()) + " at line " + std::to_string(std::max(i, header_line)));
    }
  }
  for (const auto &path : paths)
    for (auto parent = fs::u8path(path).parent_path(); !parent.empty(); parent = parent.parent_path())
      require(!paths.count(parent.generic_u8string()), "Overlapping patch paths");
  return edits;
}
#endif

void apply(const fs::path &root, const J &args) {
#if defined(_WIN32)
  (void)root;
  (void)args;
  throw std::runtime_error("Patch writes are unavailable on Windows");
#else
  keys(args, {"patch"});
  auto patch = string_arg(args, "patch");
  require(!patch.empty() && patch.size() <= 700000, "Empty or oversized patch");
  if (auto risk = external_hardlink_risk(root))
    throw std::runtime_error("DENIED: " + *risk);
  std::vector<PatchEdit> edits;
  try {
    edits = parse_patch(root, patch);
  } catch (const std::runtime_error &error) {
    if (std::string_view(error.what()).substr(0, 22) == "Patch preflight failed")
      throw;
    throw std::runtime_error(std::string("Patch format error: ") + error.what() +
      patch_parse_location(patch, error.what()) +
      " Use a raw Git unified diff: diff --git a/path b/path, --- a/path, +++ b/path,"
      " and a numbered @@ -old,count +new,count @@ header. Context lines start with one space."
      " Omit Markdown fences and *** Begin Patch wrappers. Keep old/new hunk counts exact.");
  }
  require(!edits.empty(), "Patch contains no file changes");
  std::vector<std::unique_ptr<TemporaryFile>> staged(edits.size());
  for (std::size_t i = 0; i < edits.size(); ++i) {
    const auto &edit = edits[i];
    if (edit.destination.empty())
      continue;
    safe_path(root, edit.destination);
    const auto destination = root / fs::u8path(edit.destination);
    fs::create_directories(destination.parent_path());
    staged[i] = std::make_unique<TemporaryFile>(temp_path_in(destination.parent_path(), ".codex-patch"));
    std::string error;
    require(write_all(staged[i]->path, edit.result, error), "Cannot stage patch content: " + error);
    fs::permissions(staged[i]->path, edit.permissions);
  }
  for (std::size_t i = 0; i < edits.size(); ++i) {
    const auto &edit = edits[i];
    if (!edit.source.empty())
      safe_path(root, edit.source);
    if (staged[i]) {
      safe_path(root, edit.destination);
      const auto destination = root / fs::u8path(edit.destination);
      if (edit.source == edit.destination)
        fs::rename(staged[i]->path, destination);
      else {
        fs::create_hard_link(staged[i]->path, destination);
        fs::remove(staged[i]->path);
      }
      staged[i]->path.clear();
    }
    if (!edit.source.empty() && edit.source != edit.destination)
      require(fs::remove(root / fs::u8path(edit.source)), "Cannot remove patch source");
  }
  std::cout << json_dump(obj({{"applied", boolean(true)}, {"files", number(edits.size())}})) << '\n';
#endif
}
