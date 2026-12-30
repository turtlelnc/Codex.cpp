#include "files.hpp"
#include <sstream>
#include <algorithm>
#include <fstream>
#include <vector>
namespace fs = std::filesystem;
ToolResult read_file_result(const fs::path &p, size_t limit) {
  std::ifstream f(p, std::ios::binary);
  if (!f)
    return {2, "ERROR: cannot open " + p.string()};
  std::string s(limit, '\0');
  f.read(s.data(), static_cast<std::streamsize>(limit));
  s.resize(static_cast<size_t>(f.gcount()));
  const bool truncated = f && f.peek() != std::char_traits<char>::eof();
  if (f.bad())
    return {2, "ERROR: cannot read " + p.string()};
  if (truncated)
    s += "\n[truncated]";
  return {0, std::move(s)};
}
std::string slurp(const fs::path &p, size_t limit) { return read_file_result(p, limit).output; }
bool write_all(const fs::path &p, const std::string &data, std::string &err) {
  std::error_code ec;
  if (!p.parent_path().empty())
    fs::create_directories(p.parent_path(), ec);
  if (ec) {
    err = "cannot create parent directory for " + p.string() + ": " + ec.message();
    return false;
  }
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) {
    err = "cannot write " + p.string();
    return false;
  }
  f << data;
  f.close();
  if (!f) {
    err = "write failed " + p.string();
    return false;
  }
  return true;
}
ToolResult list_dir(const fs::path &p) {
  std::error_code ec;
  std::vector<std::string> rows;
  for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
    auto name = it->path().filename().string();
    if (it->is_directory(ec))
      name += '/';
    rows.push_back(std::move(name));
  }
  if (ec)
    return {2, "ERROR: cannot list " + p.string() + ": " + ec.message()};
  std::sort(rows.begin(), rows.end());
  std::ostringstream result;
  for (const auto &row : rows)
    result << row << '\n';
  return {0, result.str()};
}
bool within_root(const fs::path &root, const fs::path &target) {
  std::error_code ec;
  const fs::path r = fs::weakly_canonical(root, ec);
  fs::path t;
  if (fs::exists(target, ec))
    t = fs::weakly_canonical(target, ec);
  else
    t = fs::weakly_canonical(target.parent_path(), ec) / target.filename();
  if (ec)
    return false;
  auto ri = r.begin(), ti = t.begin();
  for (; ri != r.end(); ++ri, ++ti)
    if (ti == t.end() || *ri != *ti)
      return false;
  return true;
}
