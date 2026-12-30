static void edit_agent_group(TuiRenderer &ui, native_web::App &app) {
  using namespace native_web;
  auto prefs = app.rpc(obj({{"op", str("preferences")}}));
  auto config = field(prefs, "agent_group");
  auto &nodes = config.fields["agents"].items;
  bool enabled = flag(prefs, "subagents");
  auto list = [](const J &value) {
    std::string out;
    for (auto &entry : value.items)
      out += (out.empty() ? "" : " ") + entry.str();
    return out;
  };
  auto edit = [&](J &item, const std::string &key, const std::string &label, bool multiple = false) {
    auto value = ui.form_input(label, multiple ? list(field(item, key)) : text(item, key));
    if (!value)
      return;
    if (!multiple)
      item.fields[key] = str(*value);
    else {
      auto next = arr();
      for (auto &word : split_words(*value))
        next.items.push_back(str(word));
      item.fields[key] = std::move(next);
    }
  };
  for (;;) {
    std::vector<std::string> labels = {enabled ? "SubAgent: on" : "SubAgent: off",
                                       "Primary: " + text(config, "root"),
                                       "Shared instructions",
                                       "Group tools: " + list(field(config, "tools")),
                                       "Add agent",
                                       "Save and close",
                                       "Cancel",
                                       "Scheduling: " + text(config, "schedule", "auto"),
                                       "Input budget: " + text(config, "input_budget", "1000000"),
                                       "Workflows (" +
                                           std::to_string(field(config, "workflows").fields.size()) + ")"};
    for (auto &n : nodes)
      labels.push_back(text(n, "id") + " / " + text(n, "provider") + " / " + text(n, "model") + " -> " +
                       list(field(n, "children")));
    int action = ui.settings_menu(
        "SubAgent groups",
        "Choose a primary to activate its group. Delegation can share tasks with other providers and use "
        "additional quota. Tools: space-separated names, * for all, empty for none.",
        labels);
    if (action < 0 || action == 6)
      return;
    if (action == 0)
      enabled = !enabled;
    else if (action == 1) {
      std::vector<std::string> names;
      for (auto &n : nodes)
        names.push_back(text(n, "id"));
      int i = ui.choose("Primary agent", names);
      if (i >= 0)
        config.fields["root"] = str(names[i]);
    } else if (action == 2)
      edit(config, "prompt", "Instructions for all agents");
    else if (action == 3)
      edit(config, "tools", "Group tool names", true);
    else if (action == 4) {
      auto id = ui.form_input("Agent ID");
      if (!id || !identifier(*id))
        continue;
      nodes.push_back(obj({{"id", str(*id)},
                           {"provider", str("current")},
                           {"model", str("")},
                           {"prompt", str("")},
                           {"tools", arr()},
                           {"children", arr()}}));
    } else if (action == 5) {
      try {
        app.rpc(
            obj({{"op", str("preferences_save")}, {"subagents", boolean(enabled)}, {"agent_group", config}}));
        return;
      } catch (const std::exception &e) {
        RemoteTeamConsole::view(ui, "Cannot save", e.what());
      }
    } else {
      if (action == 7) {
        std::vector<std::string> modes = {"auto", "serial", "parallel"};
        int chosen = ui.choose("Scheduling", modes);
        if (chosen >= 0)
          config.fields["schedule"] = str(modes.at(chosen));
        continue;
      }
      if (action == 8) {
        auto limit =
            ui.form_input("Delegated input tokens per turn", text(config, "input_budget", "1000000"));
        if (limit)
          config.fields["input_budget"] = str(*limit);
        continue;
      }
      if (action == 9) {
        auto flows = field(config, "workflows", obj());
        std::vector<std::string> names = {"Create workflow"};
        for (const auto &item : flows.fields)
          names.push_back(item.first);
        int which = ui.choose("Workflows", names);
        if (which < 0)
          continue;
        auto name = which ? std::optional<std::string>{names[which]} : ui.form_input("Workflow name", "");
        if (!name || !identifier(*name))
          continue;
        auto steps = field(flows, *name, arr());
        int op = which ? ui.settings_menu(*name, RemoteTeamConsole::pretty(steps),
                                          {"Edit steps", "Delete", "Back"})
                       : 0;
        if (op == 1)
          flows.fields.erase(*name);
        else if (op == 0) {
          auto raw = ui.form_input(
              "Steps (JSON array)",
              which ? json_dump(steps)
                    : R"([{"id":"draft","type":"agent","agent":"helper","prompt":"Analyze the task"}])");
          if (!raw)
            continue;
          auto parsed = parse_json(*raw, DuplicateKeys::Reject);
          if (!parsed || parsed->kind != J::Array) {
            RemoteTeamConsole::view(ui, "Workflow", "Invalid JSON array");
            continue;
          }
          flows.fields[*name] = *parsed;
        }
        config.fields["workflows"] = flows;
        continue;
      }
      auto &n = nodes[action - 10];
      int k = ui.settings_menu(text(n, "id"), RemoteTeamConsole::pretty(n),
                               {"Provider", "Model", "Instructions", "Allowed tools", "Direct child IDs",
                                "Custom tool name", "Remove", "Back"});
      if (k == 0) {
        auto providers = app.rpc(obj({{"op", str("providers")}}));
        std::vector<std::string> ids = {"current"}, names = {"Current session provider"};
        for (auto &p : providers.get("providers")->items)
          if (text(p, "id") != "cli") {
            ids.push_back(text(p, "id"));
            names.push_back(text(p, "name"));
          }
        int i = ui.choose("Provider", names);
        if (i >= 0)
          n.fields["provider"] = str(ids[i]);
      } else if (k == 1)
        edit(n, "model", "Model ID (blank inherits current model)");
      else if (k == 2)
        edit(n, "prompt", "Role and requirements");
      else if (k == 3)
        edit(n, "tools", "Tool names", true);
      else if (k == 4)
        edit(n, "children", "Direct child IDs separated by spaces", true);
      else if (k == 5)
        edit(n, "tool", "Tool name after agent_ (blank uses subagent)");
      else if (k == 6 && nodes.size() > 1) {
        auto id = text(n, "id");
        nodes.erase(nodes.begin() + action - 10);
        for (auto &other : nodes)
          if (other.get("children")) {
            auto &children = other.fields["children"].items;
            children.erase(
                std::remove_if(children.begin(), children.end(), [&](auto &v) { return v.str() == id; }),
                children.end());
          }
        if (text(config, "root") == id)
          config.fields["root"] = nodes.front().fields["id"];
      }
    }
  }
}
