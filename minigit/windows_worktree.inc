// Included inside write.cpp with the platform's Directory and Lock types.
class WorktreeUpdate {
  struct Change {
    fs::path path, backup, staged;
    bool removed = false, installed = false;
  };
  const Directory &git;
  Directory work;
  fs::path scratch_path, index_backup;
  std::unique_ptr<Directory> scratch;
  std::map<fs::path, std::unique_ptr<Directory>> folders;
  std::vector<fs::path> created;
  std::vector<Change> changes;
  bool saved_index = false, installed_index = false, committed = false;

  static fs::path worktree_component(const std::string &name) {
    auto lower = name;
    for (auto &character : lower)
      if (character >= 'A' && character <= 'Z')
        character += 'a' - 'A';
    // DOS short names can alias repository metadata or an otherwise protected
    // worktree path.
    if (lower == ".git" || lower.find('~') != lower.npos)
      throw Error("Unsafe Windows worktree path");
    return metadata_io::component(name);
  }

  static bool regular_file(const fs::path &path) {
    const HANDLE handle = CreateFileW(
        path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
      const auto error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return false;
      throw Error("Cannot inspect checkout path");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const bool valid =
        GetFileType(handle) == FILE_TYPE_DISK &&
        GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes &
          (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        info.nNumberOfLinks == 1;
    CloseHandle(handle);
    if (!valid)
      throw Error(
          "Checkout would overwrite a directory, linked or special file");
    return true;
  }

  static bool move(const fs::path &source, const fs::path &target,
                   bool replace = false) {
    return MoveFileExW(source.c_str(), target.c_str(),
                       MOVEFILE_WRITE_THROUGH |
                           (replace ? MOVEFILE_REPLACE_EXISTING : 0)) != 0;
  }

public:
  WorktreeUpdate(const Directory &git_folder, const Repository &repo)
      : git(git_folder),
        work(repo.is_hosted() ? *repo.work_tree() : repo.git_dir()) {
    const auto prefix =
        ".minigit-checkout-" + std::to_string(GetCurrentProcessId()) + "-";
    for (unsigned i = 0; i < 100; ++i) {
      auto name = prefix + std::to_string(i);
      auto path = work.path / metadata_io::component(name);
      auto backup = git.path / metadata_io::component(name + ".index");
      if (CreateDirectoryW(path.c_str(), nullptr)) {
        try {
          scratch = std::make_unique<Directory>(work, name);
        } catch (...) {
          RemoveDirectoryW(path.c_str());
          throw;
        }
        scratch_path = std::move(path);
        index_backup = std::move(backup);
        return;
      }
      if (GetLastError() != ERROR_ALREADY_EXISTS)
        break;
    }
    throw Error("Cannot stage worktree update");
  }

  ~WorktreeUpdate() {
    bool restored = true;
    if (!committed) {
      if (installed_index) {
        const auto index = git.path / L"index";
        restored = saved_index ? move(index_backup, index, true)
                               : DeleteFileW(index.c_str()) != 0;
      }
      for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        if (it->installed && !DeleteFileW(it->path.c_str()))
          restored = false;
        if (it->removed && !move(it->backup, it->path))
          restored = false;
      }
      folders.clear();
      for (auto it = created.rbegin(); it != created.rend(); ++it)
        RemoveDirectoryW(it->c_str());
    }
    if (restored) {
      for (const auto &change : changes) {
        if (!change.backup.empty())
          DeleteFileW(change.backup.c_str());
        if (!change.staged.empty())
          DeleteFileW(change.staged.c_str());
      }
      if (saved_index)
        DeleteFileW(index_backup.c_str());
      scratch.reset();
      RemoveDirectoryW(scratch_path.c_str());
    }
  }

  void stage(const Repository &repo, const std::string &path,
             const IndexEntry *old, const IndexEntry *next) {
    const auto root_path = *repo.work_tree();
    auto &root = folders[root_path];
    if (!root)
      root = std::make_unique<Directory>(root_path);
    const Directory *folder = root.get();
    std::size_t start = 0;
    for (auto slash = path.find('/', start); slash != path.npos;
         slash = path.find('/', start)) {
      const auto part = path.substr(start, slash - start);
      const auto child = folder->path / worktree_component(part);
      auto &pinned = folders[child];
      if (!pinned) {
        const auto attrs = GetFileAttributesW(child.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
          if (GetLastError() != ERROR_FILE_NOT_FOUND || old)
            throw Error("Cannot access worktree directory");
          created.push_back(child);
          if (!CreateDirectoryW(child.c_str(), nullptr)) {
            created.pop_back();
            throw Error("Cannot create worktree directory");
          }
        }
        pinned = std::make_unique<Directory>(*folder, part);
        if (GetFileAttributesW((child / L".git").c_str()) !=
                INVALID_FILE_ATTRIBUTES ||
            GetLastError() != ERROR_FILE_NOT_FOUND)
          throw Error("Worktree path enters a nested repository");
      }
      folder = pinned.get();
      start = slash + 1;
    }
    const auto leaf = folder->path / worktree_component(path.substr(start));
    if (regular_file(leaf) != (old != nullptr))
      throw Error("Worktree path changed or contains an untracked file");
    if (next && next->mode == 0160000) {
      created.push_back(leaf);
      if (!CreateDirectoryW(leaf.c_str(), nullptr)) {
        created.pop_back();
        throw Error("Cannot create empty submodule directory");
      }
      return;
    }
    const auto key = std::to_string(changes.size());
    changes.push_back({leaf, old ? scratch->path / (key + ".old") : fs::path{},
                       next ? scratch->path / (key + ".new") : fs::path{}});
    if (next) {
      auto object = read_object(repo, next->object_id);
      if (!object || object->type != ObjectType::blob)
        throw Error("Missing target blob");
      Lock(*scratch, key + ".new").publish(object->data, false);
    }
  }

  void apply(Lock &index) {
    const auto index_path = git.path / L"index";
    if (regular_file(index_path)) {
      if (!CreateHardLinkW(index_backup.c_str(), index_path.c_str(), nullptr))
        throw Error("Cannot back up index");
      saved_index = true;
    }
    for (auto &change : changes) {
      if (!change.backup.empty()) {
        if (!regular_file(change.path) || !move(change.path, change.backup))
          throw Error("Cannot back up worktree file");
        change.removed = true;
      }
      if (!change.staged.empty()) {
        if (!move(change.staged, change.path))
          throw Error("Cannot install worktree file");
        change.installed = true;
      }
    }
    index.install();
    installed_index = true;
  }

  void finish() { committed = true; }
};
