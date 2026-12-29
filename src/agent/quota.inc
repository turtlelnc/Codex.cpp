enum class ApiStyle { Responses, ChatCompletions };
static const char *api_style_name(ApiStyle s) { return s == ApiStyle::Responses ? "responses" : "chat"; }
struct CodexQuota {
  bool available = false;
  long long reset = 0;
  std::string report, brief;
};
static std::optional<CodexQuota> parse_codex_quota(const std::string &raw, long long now) {
  auto j = parse_json(raw);
  if (!j || !j->get("rate_limit"))
    return {};
  CodexQuota q;
  std::ostringstream out;
  if (auto plan = j->get("plan_type"))
    out << "Plan: " << plan->str() << '\n';
  auto bucket = [&](const Json *limit, const std::string &name, bool relevant = true) {
    if (!limit || limit->kind != Json::Object)
      return;
    const bool reached = at(limit, "limit_reached") && at(limit, "limit_reached")->value == "true";
    out << name << ": " << (reached ? "limit reached" : "available") << '\n';
    for (const char *key : {"primary_window", "secondary_window"}) {
      auto w = limit->get(key);
      if (!w || w->kind != Json::Object)
        continue;
      try {
        auto used = w->get("used_percent"), reset = w->get("reset_at"), span = w->get("limit_window_seconds");
        if (!used || !reset)
          continue;
        const auto stamp = std::stoll(reset->value);
        out << "  " << (span ? std::to_string(std::stoll(span->value) / 3600) + "h" : std::string(key))
            << ": " << used->value << "% used; resets in " << std::max(0LL, stamp - now) / 3600 << "h "
            << (std::max(0LL, stamp - now) % 3600) / 60 << "m\n";
        if (relevant) {
          const long long hours = span ? std::stoll(span->value) / 3600 : 0;
          const int left = std::max(0, std::min(100, 100 - static_cast<int>(std::stod(used->value) + 0.5)));
          if (!q.brief.empty())
            q.brief += " · ";
          q.brief += (hours >= 24 ? std::to_string(hours / 24) + "d"
                      : hours > 0 ? std::to_string(hours) + "h"
                                  : std::string(std::string(key) == "primary_window" ? "5h" : "wk")) +
                     " " + std::to_string(left) + "%";
        }
        if (relevant && reached && std::stod(used->value) >= 100 && stamp > now)
          q.reset = std::max(q.reset, stamp);
      } catch (...) {
      }
    }
  };
  bucket(j->get("rate_limit"), "Codex");
  if (auto extra = j->get("additional_rate_limits"); extra && extra->kind == Json::Array)
    for (const auto &b : extra->items)
      bucket(b.get("rate_limit"), "Additional quota", false);
  auto main = j->get("rate_limit");
  q.available = at(main, "allowed") && at(main, "allowed")->value == "true" && at(main, "limit_reached") &&
                at(main, "limit_reached")->value == "false";
  q.report = out.str();
  return q;
}
static std::optional<CodexQuota> read_codex_quota(std::string &err, bool renew = true) {
  auto a = load_auth();
  if (!a) {
    err = "Not signed in. Run --provider codex --login.";
    return {};
  }
  if (a->expires <= epoch_now() + 90) {
    if (!renew) {
      err = "Login token expired; run /status or --quota to refresh";
      return {};
    }
    if (!refresh_auth(*a, err))
      return {};
  }
  auto request = [&]() {
    std::vector<std::string> h = {"Authorization: Bearer " + a->access, "Accept: application/json"};
    if (!a->account.empty())
      h.push_back("ChatGPT-Account-ID: " + a->account);
    return web_post("https://chatgpt.com/backend-api/wham/usage", "", "application/json", h, true);
  };
  auto r = request();
  if (r.status == 401 && renew && refresh_auth(*a, err))
    r = request();
  if (r.status != 200 || !r.error.empty()) {
    err = "Quota query failed (HTTP " + std::to_string(r.status) + ")";
    return {};
  }
  auto q = parse_codex_quota(r.body, epoch_now());
  if (!q)
    err = "Invalid quota response";
  return q;
}
