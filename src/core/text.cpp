#include "text.hpp"
#include <sstream>
#include <cstdint>
#include <cstdlib>
std::string trim(std::string s) {
  const auto a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos)
    return {};
  const auto b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}
std::string base64_encode(std::string_view raw) {
  static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((raw.size() + 2) / 3 * 4);
  for (size_t i = 0; i < raw.size(); i += 3) {
    const unsigned a = static_cast<unsigned char>(raw[i]);
    const unsigned b = i + 1 < raw.size() ? static_cast<unsigned char>(raw[i + 1]) : 0;
    const unsigned c = i + 2 < raw.size() ? static_cast<unsigned char>(raw[i + 2]) : 0;
    out += alphabet[a >> 2];
    out += alphabet[((a & 3) << 4) | (b >> 4)];
    out += i + 1 < raw.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
    out += i + 2 < raw.size() ? alphabet[c & 63] : '=';
  }
  return out;
}
std::string command_arguments(const std::string &line) {
  const size_t p = line.find_first_of(" \t\r\n");
  return p == std::string::npos ? std::string() : trim(line.substr(p + 1));
}
std::vector<std::string> split_words(const std::string &text) {
  std::istringstream in(text);
  std::vector<std::string> out;
  std::string word;
  while (in >> word)
    out.push_back(word);
  return out;
}
std::string safe_terminal_text(const std::string &text) {
  std::string out;
  for (size_t i = 0; i < text.size();) {
    const auto c = static_cast<unsigned char>(text[i]);
    size_t n = 1;
    uint32_t cp = c;
    if (c >= 128) {
      n = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
      if (!n || i + n > text.size()) {
        ++i;
        continue;
      }
      cp = c & ((1u << (7 - n)) - 1);
      bool valid = true;
      for (size_t k = 1; k < n; ++k) {
        auto next = static_cast<unsigned char>(text[i + k]);
        if ((next & 0xc0) != 0x80) {
          valid = false;
          break;
        }
        cp = (cp << 6) | (next & 63);
      }
      if (!valid ||
          cp < (n == 2   ? 0x80u
                : n == 3 ? 0x800u
                         : 0x10000u) ||
          cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
        ++i;
        continue;
      }
    }
    if (cp >= 32 && !(cp >= 127 && cp <= 159) && !(cp >= 0x202a && cp <= 0x202e) &&
        !(cp >= 0x2066 && cp <= 0x2069) && cp != 0x2028 && cp != 0x2029)
      out.append(text, i, n);
    i += n;
  }
  return out;
}

std::string getenv_or(const char *key, const std::string &fallback) {
  if (const char *v = std::getenv(key))
    return v;
  return fallback;
}
