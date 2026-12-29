// ---------- model catalog ----------
struct ModelInfo {
  std::string id, description, default_effort;
  std::vector<std::string> efforts;
};
static std::optional<std::vector<ModelInfo>> parse_codex_models(const std::string &raw) {
  auto j = parse_json(raw);
  auto list = j ? j->get("models") : nullptr;
  if (!list || list->kind != Json::Array)
    return {};
  std::vector<ModelInfo> out;
  for (const auto &m : list->items) {
    if (m.kind != Json::Object)
      continue;
    ModelInfo info;
    info.id = at(&m, "slug") ? at(&m, "slug")->str() : "";
    const std::string visibility = at(&m, "visibility") ? at(&m, "visibility")->str() : "";
    if (info.id.empty() || (!visibility.empty() && visibility != "list"))
      continue;
    if (auto d = at(&m, "description"))
      info.description = d->str();
    if (auto d = at(&m, "default_reasoning_level"))
      info.default_effort = d->str();
    if (auto levels = at(&m, "supported_reasoning_levels"); levels && levels->kind == Json::Array)
      for (const auto &l : levels->items)
        if (auto e = at(&l, "effort"); e && !e->str().empty())
          info.efforts.push_back(e->str());
    out.push_back(std::move(info));
  }
  return out;
}
// Standard GET /models shape (OpenAI, DeepSeek, most compatible servers). It carries no reasoning-effort data.
static std::optional<std::vector<ModelInfo>> parse_openai_models(const std::string &raw) {
  auto j = parse_json(raw);
  auto list = j ? j->get("data") : nullptr;
  if (!list || list->kind != Json::Array)
    return {};
  static const char *const skip[] = {"embedding", "whisper",  "tts",   "dall-e",  "moderation", "transcribe",
                                     "audio",     "realtime", "image", "davinci", "babbage"};
  std::vector<ModelInfo> out;
  for (const auto &m : list->items) {
    auto id = at(&m, "id");
    if (!id || id->str().empty())
      continue;
    bool drop = false;
    for (const char *word : skip)
      if (id->str().find(word) != std::string::npos)
        drop = true;
    if (!drop) {
      ModelInfo info;
      info.id = id->str();
      out.push_back(std::move(info));
    }
  }
  std::sort(out.begin(), out.end(), [](const ModelInfo &a, const ModelInfo &b) { return a.id < b.id; });
  return out;
}
static std::optional<std::vector<ModelInfo>> read_codex_models(std::string &err) {
  auto a = load_auth();
  if (!a) {
    err = "Not signed in. Run --provider codex --login.";
    return {};
  }
  if (a->expires <= epoch_now() + 90 && !refresh_auth(*a, err))
    return {};
  // This non-public endpoint hides newer models from clients that report an old version.
  const std::string url = "https://chatgpt.com/backend-api/codex/models?client_version=1.0.0";
  auto request = [&]() {
    std::vector<std::string> h = {"Authorization: Bearer " + a->access, "Accept: application/json"};
    if (!a->account.empty())
      h.push_back("ChatGPT-Account-ID: " + a->account);
    return web_post(url, "", "application/json", h, true);
  };
  auto r = request();
  if (r.status == 401 && refresh_auth(*a, err))
    r = request();
  if (r.status != 200 || !r.error.empty()) {
    err = "Model list query failed (HTTP " + std::to_string(r.status) + ")";
    return {};
  }
  auto models = parse_codex_models(r.body);
  if (!models || models->empty()) {
    err = "No models in response";
    return {};
  }
  return models;
}
static std::optional<std::vector<ModelInfo>> builtin_read_models(const ApiClient &api, std::string &err) {
  if (api.chatgpt_auth)
    return read_codex_models(err);
  std::vector<std::string> h = {"Accept: application/json"};
  if (!api.no_api_key) {
    if (api.api_key.empty()) {
      err = "API key is not set";
      return {};
    }
    h.push_back("Authorization: Bearer " + api.api_key);
  }
  auto r = web_post(api.base_url + (api.style == ApiStyle::Responses ? "/v1/models" : "/models"), "",
                    "application/json", h, true);
  if (r.status != 200 || !r.error.empty()) {
    err = "Model list not available from this provider (HTTP " + std::to_string(r.status) + ")";
    return {};
  }
  auto models = parse_openai_models(r.body);
  if (!models || models->empty()) {
    err = "No models in response";
    return {};
  }
  return models;
}

static std::optional<std::vector<ModelInfo>> read_models(const ApiClient &api, std::string &err) {
  try {
    auto result = plugin_call("model.catalog", plugin_object({{"config", api.plugin_config()}}),
                              [&](const Json &input, const plugin::Emit &) {
                                std::string why;
                                auto models = builtin_read_models(api.plugin_client(input), why);
                                if (!models)
                                  throw std::runtime_error(why);
                                Json list;
                                list.kind = Json::Array;
                                for (const auto &model : *models) {
                                  Json efforts;
                                  efforts.kind = Json::Array;
                                  for (const auto &effort : model.efforts)
                                    efforts.items.push_back(plugin_string(effort));
                                  list.items.push_back(
                                      plugin_object({{"id", plugin_string(model.id)},
                                                     {"description", plugin_string(model.description)},
                                                     {"default_effort", plugin_string(model.default_effort)},
                                                     {"efforts", efforts}}));
                                }
                                return list;
                              });
    if (result.kind != Json::Array)
      throw std::runtime_error("Plugin model catalog must be an array");
    std::vector<ModelInfo> models;
    for (const auto &value : result.items) {
      ModelInfo model;
      model.id = plugin_text(value, "id");
      model.description = plugin_text(value, "description");
      model.default_effort = plugin_text(value, "default_effort");
      if (auto efforts = value.get("efforts"); efforts && efforts->kind == Json::Array)
        for (const auto &effort : efforts->items)
          if (effort.kind == Json::String)
            model.efforts.push_back(effort.str());
      models.push_back(std::move(model));
    }
    return models;
  } catch (const std::exception &e) {
    err = e.what();
    return {};
  }
}
