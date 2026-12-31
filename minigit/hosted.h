#pragma once
#include "repository.h"

namespace minigit {
std::string resolve_commit(const Repository &repo, std::string_view reference);
#ifndef _WIN32
void initialize_bare(const std::filesystem::path &directory, std::string_view branch);
void fetch_local(const Repository &repo, const Repository &source, std::string_view refspec);
#endif
} // namespace minigit
