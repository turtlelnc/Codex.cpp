#include "json.hpp"
#include <sstream>
#include <utility>
std::string json_escape(std::string_view s) {
  std::ostringstream o;
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      o << "\\\"";
      break;
    case '\\':
      o << "\\\\";
      break;
    case '\b':
      o << "\\b";
      break;
    case '\f':
      o << "\\f";
      break;
    case '\n':
      o << "\\n";
      break;
    case '\r':
      o << "\\r";
      break;
    case '\t':
      o << "\\t";
      break;
    default:
      if (c < 0x20) {
        static constexpr char hex[] = "0123456789abcdef";
        o << "\\u00" << hex[(c >> 4) & 15] << hex[c & 15];
      } else
        o << static_cast<char>(c);
    }
  }
  return o.str();
}
namespace {
// ---------- bounded JSON reader ----------
// Parse complete values before selecting keys: API envelopes may contain repeated
// names in unrelated nested objects and providers may return multiple calls.
static bool json_number_valid(const std::string &token) {
  size_t pos = 0;
  auto take = [&](char c) {
    if (pos == token.size() || token[pos] != c)
      return false;
    ++pos;
    return true;
  };
  auto digits = [&] {
    const auto start = pos;
    while (pos < token.size() && token[pos] >= '0' && token[pos] <= '9')
      ++pos;
    return pos != start;
  };
  take('-');
  if (!take('0') && !digits())
    return false;
  if (take('.') && !digits())
    return false;
  if (take('e') || take('E')) {
    if (!take('+'))
      take('-');
    if (!digits())
      return false;
  }
  return pos == token.size();
}
struct JsonReader {
  const std::string &s;
  size_t i = 0;
  int depth = 0;
  bool unique_keys = false;
  void ws() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r' || s[i] == '\t'))
      ++i;
  }
  bool string(std::string &out) {
    if (i == s.size() || s[i++] != '"')
      return false;
    while (i < s.size()) {
      unsigned char c = static_cast<unsigned char>(s[i++]);
      if (c == '"')
        return true;
      if (c < 0x20)
        return false;
      if (c != '\\') {
        out += static_cast<char>(c);
        continue;
      }
      if (i == s.size())
        return false;
      char e = s[i++];
      switch (e) {
      case '"':
        out += '"';
        break;
      case '\\':
        out += '\\';
        break;
      case '/':
        out += '/';
        break;
      case 'b':
        out += '\b';
        break;
      case 'f':
        out += '\f';
        break;
      case 'n':
        out += '\n';
        break;
      case 'r':
        out += '\r';
        break;
      case 't':
        out += '\t';
        break;
      case 'u': {
        auto hex = [&]() -> int {
          if (i + 4 > s.size())
            return -1;
          int v = 0;
          for (int k = 0; k < 4; ++k) {
            char h = s[i++];
            v *= 16;
            if (h >= '0' && h <= '9')
              v += h - '0';
            else if (h >= 'a' && h <= 'f')
              v += h - 'a' + 10;
            else if (h >= 'A' && h <= 'F')
              v += h - 'A' + 10;
            else
              return -1;
          }
          return v;
        };
        int cp = hex();
        if (cp < 0)
          return false;
        if (cp >= 0xd800 && cp <= 0xdbff) {
          if (i + 2 > s.size() || s[i++] != '\\' || s[i++] != 'u')
            return false;
          int lo = hex();
          if (lo < 0xdc00 || lo > 0xdfff)
            return false;
          cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        } else if (cp >= 0xdc00 && cp <= 0xdfff)
          return false;
        if (cp < 0x80)
          out += char(cp);
        else if (cp < 0x800) {
          out += char(0xc0 | (cp >> 6));
          out += char(0x80 | (cp & 63));
        } else if (cp < 0x10000) {
          out += char(0xe0 | (cp >> 12));
          out += char(0x80 | ((cp >> 6) & 63));
          out += char(0x80 | (cp & 63));
        } else {
          out += char(0xf0 | (cp >> 18));
          out += char(0x80 | ((cp >> 12) & 63));
          out += char(0x80 | ((cp >> 6) & 63));
          out += char(0x80 | (cp & 63));
        }
        break;
      }
      default:
        return false;
      }
    }
    return false;
  }
  bool parse(Json &v) {
    ws();
    if (i >= s.size() || ++depth > 64)
      return false;
    char c = s[i];
    bool ok = false;
    if (c == '"') {
      v.kind = Json::String;
      ok = string(v.value);
    } else if (c == '{' || c == '[') {
      bool obj = c == '{';
      v.kind = obj ? Json::Object : Json::Array;
      ++i;
      ws();
      if (i < s.size() && s[i] == (obj ? '}' : ']')) {
        ++i;
        ok = true;
      } else
        while (i < s.size()) {
          std::string key;
          if (obj) {
            if (!string(key))
              break;
            ws();
            if (i == s.size() || s[i++] != ':')
              break;
          }
          Json child;
          if (!parse(child))
            break;
          if (obj) {
            if (unique_keys && v.fields.count(key))
              return false;
            v.fields[key] = std::move(child);
          } else
            v.items.push_back(std::move(child));
          ws();
          if (i == s.size())
            break;
          if (s[i] == (obj ? '}' : ']')) {
            ++i;
            ok = true;
            break;
          }
          if (s[i++] != ',')
            break;
          ws();
        }
    } else {
      size_t start = i;
      while (i < s.size() && s[i] != ',' && s[i] != ']' && s[i] != '}' && s[i] != ' ' && s[i] != '\n' &&
             s[i] != '\r' && s[i] != '\t')
        ++i;
      v.value = s.substr(start, i - start);
      v.kind = v.value == "null" ? Json::Null : Json::Other;
      ok = v.value == "null" || v.value == "true" || v.value == "false" || json_number_valid(v.value);
    }
    --depth;
    return ok;
  }
  std::optional<Json> complete() {
    Json v;
    if (!parse(v))
      return {};
    ws();
    if (i != s.size())
      return {};
    return v;
  }
};
} // namespace
std::optional<Json> parse_json(const std::string &s, DuplicateKeys duplicates) {
  JsonReader reader{s};
  reader.unique_keys = duplicates == DuplicateKeys::Reject;
  return reader.complete();
}
std::string json_dump(const Json &j) {
  if (j.kind == Json::String)
    return "\"" + json_escape(j.value) + "\"";
  if (j.kind == Json::Null)
    return "null";
  if (j.kind == Json::Other)
    return j.value;
  if (j.kind == Json::Array) {
    std::string s = "[";
    for (const auto &x : j.items) {
      if (s.size() > 1)
        s += ',';
      s += json_dump(x);
    }
    return s + "]";
  }
  std::string s = "{";
  for (const auto &[k, v] : j.fields) {
    if (s.size() > 1)
      s += ',';
    s += "\"" + json_escape(k) + "\":" + json_dump(v);
  }
  return s + "}";
}
const Json *at(const Json *x, const std::string &key) { return x ? x->get(key) : nullptr; }
std::optional<std::string> json_string_field(const std::string &json, const std::string &key, size_t) {
  auto v = parse_json(json);
  if (!v)
    return {};
  auto field = v->get(key);
  if (!field || field->kind != Json::String)
    return {};
  return field->value;
}
