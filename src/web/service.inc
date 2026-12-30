struct WebSession {
  std::string user, csrf;
  std::time_t expires = 0;
};

static_assert(std::atomic<bool>::is_always_lock_free, "Signal flag must be lock-free");
void stop_service(int) { stopping_service = 1; }
struct Service {
  fs::path binary, web, home;
  std::string origin, host = "127.0.0.1", authority;
  int port = 8765;
  bool direct_access = false;
  std::unique_ptr<App> local;
  std::recursive_mutex mutex;
  std::map<std::string, WebSession> sessions;
  std::map<std::string, std::pair<std::time_t, int>> failures;
  virtual ~Service() = default;
  virtual bool hosted() const { return false; }
  virtual bool login(const std::string &, const std::string &) { return false; }
  virtual J dispatch(const std::string &, const J &message) { return local->rpc(message, true, ""); }
  virtual std::string mode() const { return "local"; }
  virtual void before_listen() {}
  virtual void begin_shutdown() {
    if (local) {
      std::lock_guard<std::recursive_mutex> lock(local->mutex);
      local->stopping = true;
      if (local->child)
        local->child->terminate();
    }
  }
  std::string cookie_name() const {
    return (hosted() ? "codex_session_" : "codex_local_session_") + std::to_string(port);
  }
  std::string cookie(const std::string &token) {
    return cookie_name() + "=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=28800" +
           (origin.rfind("https://", 0) == 0 ? std::string("; Secure") : "");
  }
  std::pair<std::string, WebSession> authenticate(const Request &req) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto raw = req.headers.count("cookie") ? req.headers.at("cookie") : "";
    std::istringstream stream(raw);
    std::string part, token;
    while (std::getline(stream, part, ';')) {
      part = trim(part);
      auto prefix = cookie_name() + "=";
      if (part.rfind(prefix, 0) == 0)
        token = part.substr(prefix.size());
    }
    auto found = sessions.find(token);
    if (found != sessions.end() && found->second.expires > std::time(nullptr))
      return *found;
    return {};
  }
  std::pair<std::string, WebSession> issue(const std::string &user) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto now = std::time(nullptr);
    for (auto it = sessions.begin(); it != sessions.end();)
      if (it->second.expires <= now)
        it = sessions.erase(it);
      else
        ++it;
    require(sessions.size() < 2048, "Too many active sessions");
    auto token = entropy();
    WebSession item{user, entropy(), now + 28800};
    sessions[token] = item;
    return {token, item};
  }
  void handle(Socket fd) {
    try {
      auto req = request(fd);
      auto allowed_origin = origin;
      if (direct_access) {
        auto incoming = req.headers["host"];
        auto colon = incoming.rfind(':');
        auto address = colon == std::string::npos ? incoming : incoming.substr(0, colon);
        auto incoming_port = colon == std::string::npos ? "80" : incoming.substr(colon + 1);
        require(incoming_port == std::to_string(port), "Host port refused");
        bool local_name = address == "localhost" && (host == "0.0.0.0" || host.rfind("127.", 0) == 0);
        require(local_name || (ipv4_address(address) && (host == "0.0.0.0" || address == host)),
                "Direct mode requires a listener IP; configure --origin for DNS names");
        allowed_origin = browser_origin("http://" + incoming);
      } else
        require(req.headers["host"] == authority, "Host refused");
      if (req.headers.count("origin"))
        require(req.headers["origin"] == allowed_origin, "Origin refused");
      if (req.path.rfind("/api/", 0) == 0 && req.headers.count("sec-fetch-site"))
        require(req.headers["sec-fetch-site"] == "same-origin" || req.headers["sec-fetch-site"] == "none",
                "Cross-site request refused");
      if (req.method == "GET" &&
          (req.path == "/" || req.path == "/app.js" || req.path == "/style.css" || req.path == "/plugin.js" ||
           req.path == "/markdown.js" || req.path == "/vendor/marked.umd.js" ||
           req.path == "/vendor/katex.min.js" || req.path == "/math.js" || req.path == "/vendor/katex.css" ||
           (req.path.rfind("/vendor/fonts/", 0) == 0 && !codex_resource(req.path.substr(1)).empty()))) {
        auto name = req.path == "/" ? "index.html" : req.path.substr(1);
        auto mime = name.rfind("vendor/fonts/", 0) == 0 ? "font/woff2"
                    : req.path == "/"                   ? "text/html; charset=utf-8"
                    : (req.path != "/style.css" && req.path != "/vendor/katex.css")
                        ? "text/javascript; charset=utf-8"
                        : "text/css; charset=utf-8";
        reply(fd, 200, web.empty() ? std::string(codex_resource(name)) : read_bytes(web / name), mime);
        return;
      }
      if (req.method == "GET" && req.path == "/api/protocol") {
        response(fd, 200, team_protocol_description(mode()));
        return;
      }
      auto authenticated = authenticate(req);
      if (req.method == "GET" && req.path == "/api/me") {
        bool fresh = false;
        if (authenticated.first.empty() && !hosted()) {
          authenticated = issue("local");
          fresh = true;
        }
        if (authenticated.first.empty()) {
          response(fd, 401, obj({{"error", str("Login required")}, {"mode", str(mode())}}));
          return;
        }
        auto &user = authenticated.second;
        response(fd, 200,
                 obj({{"username", str(user.user)},
                      {"csrf", str(user.csrf)},
                      {"expires", number(user.expires)},
                      {"plugins", plugin_web_catalog()},
                      {"mode", str(mode())},
                      {"welcome", str(opening_line())},
                      {"protocol", team_protocol_description(mode())}}),
                 fresh ? cookie(authenticated.first) : "");
        return;
      }
      if (req.method == "GET" && req.path == "/api/plugins") {
        require(!authenticated.first.empty(), "Login required");
        response(fd, 200, *parse_json(plugin_inspect()));
        return;
      }
      if (req.method == "GET" && req.path.rfind("/plugin/", 0) == 0) {
        require(!authenticated.first.empty(), "Login required");
        for (const auto &module : plugin_web_modules) {
          const auto base = "/plugin/" + module.id + "/";
          std::string asset;
          if (req.path == base + "entry.js")
            asset = module.entry;
          if (req.path == base + "style.css")
            asset = module.style;
          if (asset.empty())
            continue;
          auto path = module.root / fs::u8path(asset);
          std::error_code ec;
          require(within_root(module.root, path) && fs::is_regular_file(path, ec) && !ec &&
                      fs::file_size(path, ec) <= 4 * 1024 * 1024 && !ec,
                  "Invalid Plugin asset");
          reply(fd, 200, read_bytes(path),
                req.path == base + "entry.js" ? "text/javascript; charset=utf-8" : "text/css; charset=utf-8");
          return;
        }
        throw std::runtime_error("Plugin asset not found");
      }
      require(req.method == "POST", "Unknown route");
      require(lower(req.headers["content-type"]).rfind("application/json", 0) == 0,
              "Expected application/json");
      auto parsed = parse_json(req.body);
      require(parsed && parsed->kind == J::Object, "Expected JSON object");
      auto &body = *parsed;
      if (req.path == "/api/login") {
        require(hosted(), "Local service uses same-origin sessions");
        auto name = text(body, "username"), password = text(body, "password");
        require(name.size() <= 128 && password.size() <= 4096, "Invalid login");
        {
          std::lock_guard<std::recursive_mutex> lock(mutex);
          auto now = std::time(nullptr);
          for (auto it = failures.begin(); it != failures.end();)
            if (now - it->second.first >= 60)
              it = failures.erase(it);
            else
              ++it;
          require(failures.size() < 4096, "Login capacity reached");
          auto &entry = failures[name];
          if (now - entry.first >= 60)
            entry = {now, 0};
          require(entry.second++ < 10, "Too many login attempts; wait one minute");
        }
        require(login(name, password), "Invalid login");
        auto created = issue(name);
        response(fd, 200, obj({{"ok", boolean(true)}}), cookie(created.first));
        return;
      }
      if (authenticated.first.empty()) {
        response(fd, 401, obj({{"error", str("Login required")}}));
        return;
      }
      require(same(req.headers["x-csrf-token"], authenticated.second.csrf), "CSRF token required");
      if (req.path == "/api/logout") {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        sessions.erase(authenticated.first);
        response(fd, 200, obj({{"ok", boolean(true)}}),
                 cookie_name() + "=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0");
        return;
      }
      require(req.path == "/api/rpc", "Unknown route");
      const TeamAdapter *codec = nullptr;
      auto selected = req.headers.find("x-codex-protocol");
      if (hosted() || selected != req.headers.end()) {
        int wire = selected == req.headers.end() ? 0 : team_wire_version(selected->second);
        if (wire != 1) {
          codec = team_adapter(wire, false);
          if (!codec) {
            response(fd, 426,
                     obj({{"error", str("Incompatible team protocol; reconnect with a supported client or "
                                        "explicitly configure a compatibility adapter")},
                          {"protocol", team_protocol_description(mode())}}));
            return;
          }
        }
      }
      auto canonical = team_decode_request(body, codec);
      // Decoding cannot create/move operation, actor, scope, approval, dedup or
      // fingerprint fields. Existing dispatch validates their types and values.
      auto result = dispatch(authenticated.second.user, canonical);
      response(fd, 200, obj({{"result", team_encode_result(std::move(result), codec)}}));
    } catch (const std::exception &e) {
      response(fd, 400, obj({{"error", str(e.what())}}));
    }
  }
  void listen() {
    (void)team_protocol_description(mode());
    before_listen();
#if defined(_WIN32)
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock initialization failed");
    struct WinsockCleanup { ~WinsockCleanup() { WSACleanup(); } } winsock;
#endif
    ScopedSocket listener_guard(::socket(AF_INET, SOCK_STREAM, 0));
    const auto listener = listener_guard.fd;
    require(listener != invalid_socket, "Cannot create web socket");
#if !defined(_WIN32)
    ::fcntl(listener, F_SETFD, FD_CLOEXEC);
#endif
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    require(inet_pton(AF_INET, host.c_str(), &address.sin_addr) == 1, "Use an IPv4 bind address");
    if (::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
      throw std::runtime_error("Cannot bind web port");
    }
    require(::listen(listener, 32) == 0, "Cannot listen on web port");
    std::mutex queue_mutex;
    std::condition_variable ready;
    std::deque<Socket> queue;
    bool stopped = false;
    std::vector<std::thread> threads;
    // Also join the workers if creating a subsequent thread or accepting fails.
    struct WorkerCleanup {
      std::mutex &mutex;
      std::condition_variable &ready;
      std::deque<Socket> &queue;
      bool &stopped;
      std::vector<std::thread> &threads;
      ~WorkerCleanup() {
        {
          std::lock_guard<std::mutex> lock(mutex);
          stopped = true;
          for (auto fd : queue) close_socket(fd);
          queue.clear();
        }
        ready.notify_all();
        for (auto &thread : threads) thread.join();
      }
    } cleanup{queue_mutex, ready, queue, stopped, threads};
    for (int i = 0; i < 8; ++i)
      threads.emplace_back([&]() {
        while (true) {
          Socket fd;
          {
            std::unique_lock<std::mutex> lock(queue_mutex);
            ready.wait(lock, [&] { return stopped || !queue.empty(); });
            if (stopped && queue.empty())
              return;
            fd = queue.front();
            queue.pop_front();
          }
          ScopedSocket connection(fd);
          handle(fd);
        }
      });
    ::signal(SIGINT, stop_service);
    ::signal(SIGTERM, stop_service);
    std::cout << "Codex.cpp native " << mode() << " web: " << origin << "\nNo Python runtime required.\n"
              << std::flush;
    if (hosted())
      std::cout << "Listening on " << host << ":" << port
                << (direct_access ? " (direct HTTP; connect using the server IP)"
                                  : " (configured access origin)")
                << "\n"
                << std::flush;
    while (!stopping_service) {
      if (!socket_readable(listener, 200))
        continue;
      ScopedSocket connection(::accept(listener, nullptr, nullptr));
      const auto fd = connection.fd;
      if (fd == invalid_socket)
        continue;
#if !defined(_WIN32)
      ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
      {
        std::lock_guard<std::mutex> lock(queue_mutex);
        if (queue.size() >= 32)
          continue;
        queue.push_back(fd);
        connection.fd = invalid_socket;
      }
      ready.notify_one();
    }
    begin_shutdown();
  }
};
