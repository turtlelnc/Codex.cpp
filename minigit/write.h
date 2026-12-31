#pragma once
#include "repository.h"

#ifndef _WIN32
namespace minigit {
void initialize(const std::filesystem::path &root, std::string_view format);
void stage(const Repository &repo, const std::vector<std::string> &paths);
std::string commit(const Repository &repo, const std::string &message,
                   const std::string &name, const std::string &email);
} // namespace minigit
#endif
