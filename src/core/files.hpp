#pragma once
#include <string>
#include <filesystem>
#include <cstddef>
std::string slurp(const std::filesystem::path &p, std::size_t limit = 200000);
bool write_all(const std::filesystem::path &p, const std::string &data, std::string &err);
std::string list_dir(const std::filesystem::path &p);
bool within_root(const std::filesystem::path &root, const std::filesystem::path &target);
