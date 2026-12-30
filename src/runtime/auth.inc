// ChatGPT device authorization. Credentials belong to this program and are
// deliberately separate from ~/.codex/auth.json.
static constexpr const char *kAuthIssuer = "https://auth.openai.com";
static constexpr const char *kOAuthClient = "app_EMoamEEZ73f0CkXaXp7hrann";
static fs::path own_auth_path() {
  return fs::path(getenv_or("CODEX_CPP_HOME", getenv_or("HOME", getenv_or("USERPROFILE")) + "/.codex-cpp")) /
         "auth.json";
}
static std::string form_encode(const std::string &s) {
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~')
      out += char(c);
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}
static std::optional<std::string> base64url_decode(std::string s) {
  std::string out;
  int val = 0, bits = -8;
  for (char c : s) {
    if (c == '=')
      break;
    int n = c >= 'A' && c <= 'Z'   ? c - 'A'
            : c >= 'a' && c <= 'z' ? c - 'a' + 26
            : c >= '0' && c <= '9' ? c - '0' + 52
            : c == '-'             ? 62
            : c == '_'             ? 63
                                   : -1;
    if (n < 0)
      return {};
    val = (val << 6) | n;
    bits += 6;
    if (bits >= 0) {
      out += char((val >> bits) & 255);
      bits -= 8;
    }
  }
  return out;
}
static std::optional<Json> jwt_claims(const std::string &token) {
  auto a = token.find('.'), b = token.find('.', a == std::string::npos ? a : a + 1);
  if (a == std::string::npos || b == std::string::npos)
    return {};
  auto decoded = base64url_decode(token.substr(a + 1, b - a - 1));
  return decoded ? parse_json(*decoded) : std::nullopt;
}
static std::string account_from_jwt(const std::string &token) {
  auto j = jwt_claims(token);
  if (!j)
    return {};
  auto nested = j->get("https://api.openai.com/auth");
  auto id = at(nested, "chatgpt_account_id");
  return id ? id->str() : "";
}
static WebReply web_post(const std::string &url, const std::string &body, const std::string &content_type,
                         const std::vector<std::string> &headers = {}, bool get = false) {
  auto all = headers;
  all.push_back("Content-Type: " + content_type);
  return native_http(url, body, all, get);
}

struct OwnAuth {
  std::string access, refresh, id, account;
  long long expires = 0;
};
static bool save_auth(const OwnAuth &a, std::string &err) {
  fs::path p = own_auth_path();
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  if (ec) {
    err = "cannot create credential directory";
    return false;
  }
#if !defined(_WIN32)
  fs::permissions(p.parent_path(), fs::perms::owner_all, fs::perm_options::replace, ec);
#endif
  fs::path tmp = p;
  tmp += "." + random_id("tmp");
  std::string data = "{\"access_token\":\"" + json_escape(a.access) + "\",\"refresh_token\":\"" +
                     json_escape(a.refresh) + "\",\"id_token\":\"" + json_escape(a.id) +
                     "\",\"account_id\":\"" + json_escape(a.account) +
                     "\",\"expires_at\":" + std::to_string(a.expires) + "}";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
      err = "cannot save credentials";
      return false;
    }
    f << data;
  }
#if !defined(_WIN32)
  fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
#endif
  fs::rename(tmp, p, ec);
  if (ec) {
    fs::remove(tmp);
    err = "cannot replace credential file";
    return false;
  }
  return true;
}
static std::optional<OwnAuth> load_auth() {
  auto p = own_auth_path();
  std::error_code ec;
  if (!fs::is_regular_file(p, ec))
    return {};
#if !defined(_WIN32)
  auto perms = fs::status(p, ec).permissions();
  if (ec || (perms & (fs::perms::group_all | fs::perms::others_all)) != fs::perms::none)
    return {};
#endif
  auto j = parse_json(slurp(p, 200000));
  if (!j)
    return {};
  OwnAuth a;
  auto get = [&](const char *key) {
    auto v = j->get(key);
    return v ? v->str() : "";
  };
  a.access = get("access_token");
  a.refresh = get("refresh_token");
  a.id = get("id_token");
  a.account = get("account_id");
  if (auto e = j->get("expires_at")) {
    try {
      a.expires = std::stoll(e->value);
    } catch (...) {
    }
  }
  return a.access.empty() || a.refresh.empty() ? std::nullopt : std::optional<OwnAuth>(a);
}
static long long epoch_now() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}
static bool receive_tokens(const std::string &raw, OwnAuth &a, std::string &err) {
  auto j = parse_json(raw);
  if (!j) {
    err = "invalid OAuth token response";
    return false;
  }
  auto get = [&](const char *key) {
    auto v = j->get(key);
    return v ? v->str() : "";
  };
  auto access = get("access_token"), refresh = get("refresh_token"), id = get("id_token");
  if (access.empty()) {
    err = "OAuth response did not contain an access token";
    return false;
  }
  a.access = access;
  if (!refresh.empty())
    a.refresh = refresh;
  if (!id.empty())
    a.id = id;
  a.account = account_from_jwt(a.id);
  long long seconds = 3600;
  if (auto e = j->get("expires_in")) {
    try {
      seconds = std::stoll(e->value);
    } catch (...) {
    }
  }
  a.expires = epoch_now() + std::max<long long>(60, seconds);
  return true;
}
static bool refresh_auth(OwnAuth &a, std::string &err) {
  std::string body = "grant_type=refresh_token&client_id=" + form_encode(kOAuthClient) +
                     "&refresh_token=" + form_encode(a.refresh);
  auto r = web_post(std::string(kAuthIssuer) + "/oauth/token", body, "application/x-www-form-urlencoded");
  if (!r.error.empty() || r.status != 200) {
    err = "token refresh failed (HTTP " + std::to_string(r.status) + ") " + r.error;
    return false;
  }
  if (!receive_tokens(r.body, a, err))
    return false;
  return save_auth(a, err);
}
static bool own_device_login(std::string &err,
                             const std::function<void(const std::string &)> &announce = {}) {
  auto r = web_post(std::string(kAuthIssuer) + "/api/accounts/deviceauth/usercode",
                    "{\"client_id\":\"" + std::string(kOAuthClient) + "\"}", "application/json");
  if (!r.error.empty() || r.status != 200) {
    err = "device authorization unavailable (HTTP " + std::to_string(r.status) + ") " + r.error;
    return false;
  }
  auto j = parse_json(r.body);
  if (!j) {
    err = "invalid device authorization response";
    return false;
  }
  auto get = [&](const char *key) {
    auto v = j->get(key);
    return v ? v->str() : "";
  };
  std::string id = get("device_auth_id"), code = get("user_code");
  if (code.empty())
    code = get("usercode");
  if (id.empty() || code.empty()) {
    err = "device authorization response lacks code";
    return false;
  }
  int interval = 5;
  if (auto v = j->get("interval")) {
    try {
      interval = std::stoi(v->value);
    } catch (...) {
      try {
        interval = std::stoi(v->str());
      } catch (...) {
      }
    }
  }
  interval = std::max(1, std::min(30, interval));
  {
    const std::string notice =
        "Open https://auth.openai.com/codex/device and enter: " + code +
        "\nOnly approve this code if you started this login. Waiting up to 15 minutes... (Ctrl+C cancels)";
    if (announce)
      announce(notice);
    else
      std::cout << notice << "\n" << std::flush;
  }
  auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(15);
  while (std::chrono::steady_clock::now() < deadline) {
#if !defined(_WIN32)
    if (announce && tui_interrupt_requested) {
      tui_interrupt_requested = 0;
      err = "login cancelled";
      return false;
    }
#endif
    auto poll = web_post(std::string(kAuthIssuer) + "/api/accounts/deviceauth/token",
                         "{\"device_auth_id\":\"" + json_escape(id) + "\",\"user_code\":\"" +
                             json_escape(code) + "\"}",
                         "application/json");
    if (!poll.error.empty()) {
      err = poll.error;
      return false;
    }
    if (poll.status == 200) {
      auto data = parse_json(poll.body);
      if (!data) {
        err = "invalid authorization response";
        return false;
      }
      auto field = [&](const char *k) {
        auto v = data->get(k);
        return v ? v->str() : "";
      };
      std::string auth_code = field("authorization_code"), verifier = field("code_verifier");
      if (auth_code.empty() || verifier.empty()) {
        err = "authorization response incomplete";
        return false;
      }
      std::string form = "grant_type=authorization_code&client_id=" + form_encode(kOAuthClient) +
                         "&code=" + form_encode(auth_code) + "&code_verifier=" + form_encode(verifier) +
                         "&redirect_uri=" + form_encode(std::string(kAuthIssuer) + "/deviceauth/callback");
      auto token =
          web_post(std::string(kAuthIssuer) + "/oauth/token", form, "application/x-www-form-urlencoded");
      if (!token.error.empty() || token.status != 200) {
        err = "token exchange failed (HTTP " + std::to_string(token.status) + ") " + token.error;
        return false;
      }
      OwnAuth a;
      if (!receive_tokens(token.body, a, err))
        return false;
      return save_auth(a, err);
    }
    if (poll.status != 403 && poll.status != 404) {
      err = "authorization polling failed (HTTP " + std::to_string(poll.status) + ")";
      return false;
    }
    for (int waited = 0; waited < interval; ++waited) {
#if !defined(_WIN32)
      if (announce && tui_interrupt_requested)
        break;
#endif
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }
  err = "device authorization timed out";
  return false;
}