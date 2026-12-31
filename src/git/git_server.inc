// Private, sandboxed MiniGit worker. Only the coordinator constructs these requests.
namespace embedded_git {

static bool index_changed(const minigit::Repository &repo) {
  const auto head = minigit::head_entries(repo);
  const auto index = minigit::read_index(repo);
  if (head.size() != index.entries.size())
    return true;
  for (const auto &entry : index.entries) {
    const auto found = head.find(entry.path);
    if (entry.stage != 0 || entry.intent_to_add || found == head.end() ||
        found->second.mode != entry.mode || found->second.object_id != entry.object_id)
      return true;
  }
  return false;
}

int execute(const fs::path &directory, const fs::path &workspace, const std::vector<std::string> &args) {
  require(!args.empty(), "Missing repository operation");
  const auto &op = args[0];
  if (op == "init") {
    require(args.size() == 4 && args[1] == "--bare" && args[2].rfind("--initial-branch=", 0) == 0 &&
                fs::u8path(args[3]) == directory,
            "Unsupported initialization");
#if !defined(_WIN32)
    minigit::initialize_bare(directory, args[2].substr(17));
    return 0;
#else
    throw std::runtime_error("Hosted Git writes are unavailable on this platform");
#endif
  }

  const auto repo = minigit::Repository::hosted(directory, workspace);
  if (op == "rev-parse") {
    require(args.size() == 2, "Invalid reference request");
    std::cout << minigit::resolve_commit(repo, args[1]) << '\n';
  } else if (op == "status" || op == "ls-files") {
    const auto entries = minigit::worktree_status(repo, {}, true);
    for (const auto &entry : entries) {
      if (op == "ls-files") {
        if (entry.flags & minigit::wt_new)
          std::cout << entry.path << '\0';
      } else {
        std::cout << entry.flags << ' ' << entry.path << '\n';
      }
    }
  } else if (op == "for-each-ref") {
    for (const auto &branch : repo.branch_tips())
      std::cout << branch.first << ' ' << branch.second << '\n';
  } else if (op == "diff") {
    if (args.size() > 1 && args[1] == "--cached")
      return index_changed(repo) ? 1 : 0;
    const auto result = minigit::worktree_diff(repo, {}, 4 * 1024 * 1024);
    require(!result.truncated, "Git diff exceeds output limit");
    std::cout << result.text;
#if !defined(_WIN32)
  } else if (op == "fetch") {
    const size_t offset = args.size() > 1 && args[1] == "--no-tags" ? 2 : 1;
    require(args.size() == offset + 2, "Invalid local fetch");
    const auto source = fs::u8path(args[offset]);
    require(source.is_absolute() && fs::is_directory(fs::symlink_status(source)),
            "Only local repository transfer is allowed");
    minigit::fetch_local(repo, minigit::Repository::open(source), args[offset + 1]);
  } else if (op == "reset") {
    require(args.size() == 3 && (args[1] == "--hard" || args[1] == "--soft"), "Invalid reset");
    minigit::reset(repo, minigit::resolve_commit(repo, args[2]), args[1] == "--hard");
  } else if (op == "add") {
    require(args.size() == 2 && args[1] == "-A", "Invalid stage request");
    std::vector<std::string> paths;
    for (const auto &entry : minigit::worktree_status(repo, {}, true))
      if (entry.flags & (minigit::wt_new | minigit::wt_modified | minigit::wt_deleted | minigit::wt_typechange))
        paths.push_back(entry.path);
    if (!paths.empty())
      minigit::stage(repo, paths);
  } else if (op == "commit") {
    const auto message = std::find(args.begin(), args.end(), "-m");
    require(message != args.end() && message + 1 != args.end(), "Commit message required");
    minigit::commit(repo, *(message + 1), "Codex.cpp", "codex@localhost");
  } else if (op == "merge") {
    require(args.size() == 4 && args[1] == "--no-ff" && args[2] == "--no-edit", "Invalid merge");
    const auto conflicts = minigit::merge(repo, minigit::resolve_commit(repo, args[3]));
    for (const auto &path : conflicts)
      std::cout << path << '\n';
    return conflicts.empty() ? 0 : 1;
#endif
  } else {
    throw std::runtime_error("Unsupported repository operation");
  }
  return 0;
}

} // namespace embedded_git

int git_command_main(int argc, char **argv) {
  try {
    require(argc >= 5, "Missing internal repository arguments");
    std::vector<std::string> arguments;
    for (int i = 4; i < argc; ++i)
      arguments.push_back(argv[i]);
    return embedded_git::execute(fs::u8path(argv[2]), fs::u8path(argv[3]), arguments);
  } catch (const std::exception &error) {
    std::cerr << "MiniGit: " << error.what() << '\n';
    return 2;
  }
}
