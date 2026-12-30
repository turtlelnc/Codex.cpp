// Session owns validation, leases and replay. Stores handle byte persistence.
struct SessionStore {
  virtual ~SessionStore() = default;
  virtual bool append(const fs::path &, const std::string &) = 0;
  virtual void replace(const fs::path &, const Json &) = 0;
  virtual std::unique_ptr<std::istream> open(const fs::path &) const = 0;
  virtual bool exists(const fs::path &) const = 0;
  virtual std::string tail(const fs::path &) const = 0;
};
struct MemorySessionStore final : SessionStore {
  std::map<fs::path, std::string> records;
  bool append(const fs::path &path, const std::string &bytes) override {
    records[path] += bytes;
    return true;
  }
  void replace(const fs::path &path, const Json &values) override {
    std::string data;
    for (const auto &item : values.items)
      data += item.str() + "\n";
    records[path] = std::move(data);
  }
  bool exists(const fs::path &p) const override { return records.count(p) != 0; }
  std::unique_ptr<std::istream> open(const fs::path &p) const override {
    return std::make_unique<std::istringstream>(exists(p) ? records.at(p) : "");
  }
  std::string tail(const fs::path &p) const override {
    const auto &s = records.at(p);
    return s.substr(s.size() > transcript_tail_limit ? s.size() - transcript_tail_limit : 0);
  }
};
struct JsonlSessionStore final : SessionStore {
  bool append(const fs::path &p, const std::string &bytes) override {
    std::ofstream out(p, std::ios::app | std::ios::binary);
    out << bytes;
    out.flush();
    return bool(out);
  }
  bool exists(const fs::path &p) const override { return fs::exists(p); }
  std::unique_ptr<std::istream> open(const fs::path &p) const override {
    return std::make_unique<std::ifstream>(p, std::ios::binary);
  }
  std::string tail(const fs::path &p) const override { return transcript_tail(p); }
  void replace(const fs::path &items_path, const Json &values) override {
    // Unique staging name so concurrent writers never share a temporary file.
    fs::path staged = items_path;
    staged += "." + random_id("journal-new");
    {
      std::ofstream file(staged, std::ios::binary | std::ios::trunc);
      if (!file)
        throw std::runtime_error("Cannot stage journal");
      for (const auto &item : values.items) {
        auto parsed = item.kind == Json::String ? parse_json(item.str()) : std::optional<Json>{};
        if (!parsed || parsed->kind != Json::Object)
          throw std::runtime_error("Invalid journal item");
        file << item.str() << '\n';
      }
      file.flush();
      if (!file)
        throw std::runtime_error("Cannot save journal");
    }
    std::error_code ec;
#if defined(_WIN32)
    // Readers and antivirus scanners can briefly hold a file without delete
    // sharing. Retry only transient lock/access failures, keeping the original
    // intact. Never truncate/unlink the destination to make replacement work.
    DWORD code = ERROR_SUCCESS;
    bool replaced = false;
    for (int attempt = 0; attempt < 40; ++attempt) {
      if (MoveFileExW(staged.c_str(), items_path.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        replaced = true;
        break;
      }
      code = GetLastError();
      if (code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION && code != ERROR_ACCESS_DENIED)
        break;
      if (attempt < 39)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (!replaced) {
      fs::remove(staged, ec);
      throw std::runtime_error("Cannot replace journal (Windows error " + std::to_string(code) + ")");
    }
#else
    fs::rename(staged, items_path, ec);
    if (ec) {
      fs::remove(staged, ec);
      throw std::runtime_error("Cannot replace journal");
    }
#endif
  }
};

#ifdef CODEX_SQLITE
#include "sqlite_store.inc"
#endif
