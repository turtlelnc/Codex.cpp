#pragma once
#include <filesystem>
#include <cstddef>
#include <string>
#include <vector>
#include <utility>
struct ToolResult {
  int exit_code;
  std::string output;
  std::vector<std::string> images;
  ToolResult(int code = 0, std::string text = {}, std::vector<std::string> pictures = {})
      : exit_code(code), output(std::move(text)), images(std::move(pictures)) {}
};
ToolResult read_file_result(const std::filesystem::path &path, std::size_t limit = 200000);
std::string slurp(const std::filesystem::path &p, std::size_t limit = 200000);
bool write_all(const std::filesystem::path &p, const std::string &data, std::string &err);
ToolResult list_dir(const std::filesystem::path &p);
bool within_root(const std::filesystem::path &root, const std::filesystem::path &target);
