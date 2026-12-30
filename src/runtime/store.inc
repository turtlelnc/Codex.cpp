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
      data += item.value + "\n";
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
    std::error_code ec;
    const auto original_size = fs::file_size(p, ec);
    const bool existed = !ec;
    if (ec && ec != std::errc::no_such_file_or_directory)
      return false;
    std::ofstream out(p, std::ios::app | std::ios::binary);
    if (!out)
      return false;
    out << bytes;
    out.close();
    if (out)
      return true;
    // An unsuccessful write can still leave a prefix on disk. The session
    // lease lets us roll the stream back before a later append.
    if (existed)
      fs::resize_file(p, original_size, ec);
    else
      fs::remove(p, ec);
    if (ec)
      throw std::runtime_error("Cannot undo partial session write: " + ec.message());
    return false;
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
    struct RemoveStaged {
      const fs::path &path;
      ~RemoveStaged() {
        std::error_code ignored;
        fs::remove(path, ignored);
      }
    } cleanup{staged};
    {
      std::ofstream file(staged, std::ios::binary | std::ios::trunc);
      if (!file)
        throw std::runtime_error("Cannot stage journal");
      for (const auto &item : values.items)
        file << item.value << '\n';
      file.close();
      if (!file)
        throw std::runtime_error("Cannot save journal");
    }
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
    if (!replaced)
      throw std::runtime_error("Cannot replace journal (Windows error " + std::to_string(code) + ")");
#else
    std::error_code ec;
    fs::rename(staged, items_path, ec);
    if (ec)
      throw std::runtime_error("Cannot replace journal");
#endif
  }
};

#ifdef CODEX_SQLITE
#include "sqlite_store.inc"
#endif
