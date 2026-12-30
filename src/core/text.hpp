#pragma once
#include <string>
#include <string_view>
#include <vector>
std::string trim(std::string s);
std::string base64_encode(std::string_view raw);
std::string command_arguments(const std::string &line);
std::vector<std::string> split_words(const std::string &text);
std::string safe_terminal_text(const std::string &text);
std::string getenv_or(const char *key, const std::string &fallback = {});
