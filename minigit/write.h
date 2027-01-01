#pragma once
#include "index.h"

namespace minigit {
void initialize(const std::filesystem::path &root, std::string_view format);
void stage(const Repository &repo, const std::vector<std::string> &paths);
std::string commit(const Repository &repo, const std::string &message,
                   const std::string &name, const std::string &email);
void create_branch(const Repository &repo, const std::string &branch);
#ifndef _WIN32
void checkout(const Repository &repo, const std::string &branch);
void fast_forward(const Repository &repo, const std::string &target);
void reset(const Repository &repo, const std::string &commit_id, bool hard);
void publish_merge(const Repository &repo, const std::string &expected_head, const std::string &merge_commit);
std::string write_tree(const Repository &repo, const std::map<std::string, IndexEntry> &entries);
std::string write_object(const Repository &repo, const std::string &type, const std::string &data);
std::map<std::string, IndexEntry> commit_files(const Repository &repo, const std::string &id);
#endif
} // namespace minigit
