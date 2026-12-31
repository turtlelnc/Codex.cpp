// Embedded read-only repository operations. Included inside native_web.
bool valid_utf8(const std::string &data);
J git_review(const fs::path &root) {
  const auto repo = minigit::Repository::open(root);
  const auto patch = minigit::worktree_diff(repo, {}, 524288);
  std::vector<J> status, untracked;
  for (const auto &entry : minigit::worktree_status(repo)) {
    status.push_back(obj({{"path", str(entry.path)}, {"flags", number(entry.flags)}}));
    if (entry.flags & minigit::wt_new)
      untracked.push_back(str(entry.path));
  }
  const bool valid = valid_utf8(patch.text);
  return obj({{"head", str(patch.head)}, {"diff", str(valid ? patch.text : "[Non-UTF-8 diff omitted]")},
              {"untracked", arr(untracked)}, {"truncated", boolean(patch.truncated || !valid)},
              {"status", arr(status)}, {"backend", str("minigit")}});
}
