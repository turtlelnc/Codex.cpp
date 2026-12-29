#pragma once
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
struct Json {
  enum Kind { Null, String, Object, Array, Other } kind = Null;
  std::string value;
  std::map<std::string, Json> fields;
  std::vector<Json> items;
  const Json *get(const std::string &key) const {
    auto it = fields.find(key);
    return it == fields.end() ? nullptr : &it->second;
  }
  std::string str() const { return kind == String ? value : ""; }
};

enum class DuplicateKeys { KeepLast, Reject };
std::optional<Json> parse_json(const std::string &text, DuplicateKeys duplicates = DuplicateKeys::KeepLast);
std::string json_escape(std::string_view text);
std::string json_dump(const Json &value);
const Json *at(const Json *value, const std::string &key);
std::optional<std::string> json_string_field(const std::string &json, const std::string &key,
                                             std::size_t = 0);
