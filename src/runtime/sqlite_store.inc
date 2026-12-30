// One connection per CLI invocation. The existing session lease serializes
// turns; short transactions make replacing the context atomic for readers.
#include <sqlite3.h>
class SqliteSessionStore final : public SessionStore {
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
  using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
  void check(int rc) const {
    if (rc != SQLITE_OK)
      throw std::runtime_error(std::string("SQLite journal: ") + sqlite3_errstr(rc));
  }
  void exec(const char *sql) const { check(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr)); }
  Statement prepare(const char *sql, const fs::path &path) const {
    sqlite3_stmt *raw = nullptr;
    check(sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr));
    Statement stmt(raw, sqlite3_finalize);
    auto name = path.filename().u8string();
    check(sqlite3_bind_text(raw, 1, name.c_str(), -1, SQLITE_TRANSIENT));
    return stmt;
  }
  bool row(const Statement &stmt) const {
    int rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_ROW)
      return true;
    if (rc != SQLITE_DONE)
      check(rc);
    return false;
  }
  std::string read(const fs::path &path, bool tail_only) const {
    auto stmt = prepare(tail_only ? "SELECT bytes FROM entries WHERE stream=? ORDER BY seq DESC"
                                  : "SELECT bytes FROM entries WHERE stream=? ORDER BY seq",
                        path);
    std::string data;
    while (row(stmt)) {
      const auto size = sqlite3_column_bytes(stmt.get(), 0);
      if (!size)
        continue;
      auto bytes = static_cast<const char *>(sqlite3_column_blob(stmt.get(), 0));
      if (!bytes)
        throw std::runtime_error("Missing SQLite journal data");
      if (tail_only) {
        auto take = std::min<size_t>(size, transcript_tail_limit - data.size());
        data.insert(0, bytes + size - take, take);
        if (data.size() == transcript_tail_limit)
          break;
      } else
        data.append(bytes, size);
    }
    if (tail_only) {
      size_t i = 0;
      while (i < data.size() && (static_cast<unsigned char>(data[i]) & 0xc0) == 0x80)
        ++i;
      data.erase(0, i);
    }
    return data;
  }

public:
  explicit SqliteSessionStore(const fs::path &path) {
    sqlite3 *raw = nullptr;
    int rc = sqlite3_open_v2(path.u8string().c_str(), &raw,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
    db.reset(raw);
    check(rc);
    check(sqlite3_busy_timeout(raw, 5000));
    exec("PRAGMA trusted_schema=OFF; CREATE TABLE IF NOT EXISTS entries(seq INTEGER PRIMARY KEY,stream TEXT "
         "NOT NULL,bytes BLOB NOT NULL); CREATE INDEX IF NOT EXISTS stream_order ON entries(stream,seq)");
  }
  bool append(const fs::path &path, const std::string &data) override {
    auto stmt = prepare("INSERT INTO entries(stream,bytes) VALUES(?,?)", path);
    check(sqlite3_bind_blob64(stmt.get(), 2, data.data(), data.size(), SQLITE_TRANSIENT));
    return !row(stmt);
  }
  void replace(const fs::path &path, const Json &items) override {
    exec("BEGIN IMMEDIATE");
    try {
      auto stmt = prepare("DELETE FROM entries WHERE stream=?", path);
      row(stmt);
      if (items.items.empty())
        append(path, "");
      for (const auto &item : items.items)
        append(path, item.value + "\n");
      exec("COMMIT");
    } catch (...) {
      sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
      throw;
    }
  }
  bool exists(const fs::path &path) const override {
    return row(prepare("SELECT 1 FROM entries WHERE stream=? LIMIT 1", path));
  }
  std::unique_ptr<std::istream> open(const fs::path &path) const override {
    return std::make_unique<std::istringstream>(read(path, false));
  }
  std::string tail(const fs::path &path) const override { return read(path, true); }
  void list() const {
    auto stmt =
        prepare("SELECT stream FROM entries WHERE stream GLOB ? GROUP BY stream ORDER BY max(seq) DESC",
                "session-*.meta.json");
    while (row(stmt)) {
      std::string name = reinterpret_cast<const char *>(sqlite3_column_text(stmt.get(), 0));
      std::cout << name.substr(0, name.size() - 10) << '\n';
    }
  }
};
