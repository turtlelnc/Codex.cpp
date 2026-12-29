#include "files.hpp"
#include <sstream>
#include <algorithm>
#include <fstream>
#include <vector>
namespace fs = std::filesystem;
std::string slurp(const fs::path &p, size_t limit) {
  std::ifstream f(p, std::ios::binary);
  if (!f)
    return "ERROR: cannot open " + p.string();
  std::string s(limit, '\0');
  f.read(s.data(), static_cast<std::streamsize>(limit));
  s.resize(static_cast<size_t>(f.gcount()));
  if (!f.eof())
    s += "\n[truncated]";
  return s;
}
bool write_all(const fs::path &p, const std::string &data, std::string &err) {
  std::error_code ec;
  if (!p.parent_path().empty())
    fs::create_directories(p.parent_path(), ec);
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) {
    err = "cannot write " + p.string();
    return false;
  }
  f << data;
  if (!f) {
    err = "write failed " + p.string();
    return false;
  }
  return true;
}
std::string list_dir(const fs::path &p) {
  std::error_code ec;
  if (!fs::exists(p, ec))
    return "ERROR: path does not exist: " + p.string();
  if (!fs::is_directory(p, ec))
    return "ERROR: not a directory: " + p.string();
  std::vector<std::string> rows;
  for (const auto &e : fs::directory_iterator(p, ec)) {
    std::string n = e.path().filename().string();
    if (e.is_directory(ec))
      n += '/';
    rows.push_back(std::move(n));
  }
  std::sort(rows.begin(), rows.end());
  std::ostringstream o;
  for (const auto &row : rows)
    o << row << '\n';
  return o.str();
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
