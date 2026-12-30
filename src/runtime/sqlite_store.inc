// One connection per CLI invocation. The existing session lease serializes
// turns; short transactions make replacing the context atomic for readers.
#include <sqlite3.h>
class SqliteSessionStore final : public SessionStore {
  std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> db{nullptr, sqlite3_close_v2};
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
  class JournalBuffer final : public std::streambuf {
    Statement stmt;
    bool finished = false;

    int_type underflow() override {
      if (finished)
        return traits_type::eof();
      for (;;) {
        const int rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_DONE) {
          finished = true;
          setg(nullptr, nullptr, nullptr);
          return traits_type::eof();
        }
        if (rc != SQLITE_ROW)
          throw std::runtime_error(std::string("SQLite journal: ") + sqlite3_errstr(rc));
        const auto *bytes = static_cast<const char *>(sqlite3_column_blob(stmt.get(), 0));
        const int size = sqlite3_column_bytes(stmt.get(), 0);
        if (size > 0) {
          // SQLite owns these bytes until the next step. The get area is read-only.
          auto *begin = const_cast<char *>(bytes);
          setg(begin, begin, begin + size);
          return traits_type::to_int_type(*begin);
        }
      }
    }

  public:
    explicit JournalBuffer(Statement input) : stmt(std::move(input)) {}
  };
  class JournalStream final : public std::istream {
    JournalBuffer buffer;

  public:
    explicit JournalStream(Statement input) : std::istream(nullptr), buffer(std::move(input)) {
      rdbuf(&buffer);
      exceptions(std::ios::badbit);
    }
  };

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
    return std::make_unique<JournalStream>(
        prepare("SELECT bytes FROM entries WHERE stream=? ORDER BY seq", path));
  }
  std::string tail(const fs::path &path) const override {
    auto stmt = prepare("SELECT bytes FROM entries WHERE stream=? ORDER BY seq DESC", path);
    std::string data(transcript_tail_limit, '\0');
    size_t start = data.size();
    while (start > 0 && row(stmt)) {
      const auto *bytes = static_cast<const char *>(sqlite3_column_blob(stmt.get(), 0));
      const int size = sqlite3_column_bytes(stmt.get(), 0);
      if (size == 0)
        continue;
      const auto take = std::min<size_t>(size, start);
      start -= take;
      data.replace(start, take, bytes + size - take, take);
    }
    while (start < data.size() && (static_cast<unsigned char>(data[start]) & 0xc0) == 0x80)
      ++start;
    data.erase(0, start);
    return data;
  }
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
