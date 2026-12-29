// Provider references are identifiers. Credentials stay in the provider registry.
static J default_agents() {
  return *parse_json(R"({"root":"lead","prompt":"","tools":["*"],"agents":[
    {"id":"lead","provider":"current","model":"","prompt":"","tools":["*"],"children":["helper"]},
    {"id":"helper","provider":"current","model":"","prompt":"","tools":[],"children":[]}
  ]})");
}

#include "workflow_schema.inc"
static void validate_agents(const J &group) {
  require(group.kind == J::Object && json_dump(group).size() <= 16000, "Invalid group or more than 16 KB");
  auto check_fields = [](const J &record, const std::set<std::string> &allowed) {
    require(record.kind == J::Object, "Expected an object");
    for (auto &[key, value] : record.fields) {
      require(allowed.count(key), "Unexpected group field: " + key);
      if (key == "agents" || key == "workflows")
        continue;
      if (key == "tools" || key == "children") {
        require(value.kind == J::Array, "Expected a list for " + key);
        std::set<std::string> seen;
        for (auto &entry : value.items)
          require((identifier(entry.str()) || (key == "tools" && entry.str() == "*")) &&
                      seen.insert(entry.str()).second,
                  "Invalid or repeated " + key + " entry");
      } else
        require(value.kind == J::String && value.value.find('\0') == std::string::npos, "Invalid " + key);
    }
  };
  check_fields(group, {"root", "prompt", "tools", "agents", "schedule", "input_budget", "workflows"});
  const auto schedule = text(group, "schedule", "auto"), budget = text(group, "input_budget", "1000000");
  require(schedule == "auto" || schedule == "serial" || schedule == "parallel", "Invalid scheduling mode");
  require(!budget.empty() && budget.size() <= 8 &&
              budget.find_first_not_of("0123456789") == std::string::npos && std::stoul(budget) > 0,
          "Invalid delegated input token budget");
  const auto *nodes = group.get("agents");
  require(nodes && nodes->kind == J::Array && !nodes->items.empty() && nodes->items.size() <= 32,
          "Use 1–32 agents");
  std::map<std::string, const J *> by_id;
  std::set<std::string> tool_names;
  for (const auto &node : nodes->items) {
    check_fields(node, {"id", "provider", "model", "prompt", "tools", "children", "tool"});
    auto tool = text(node, "tool");
    require(tool.empty() || (tool.size() <= 58 && identifier(tool) && tool_names.insert(tool).second),
            "Choose a unique tool name of up to 58 characters");
    auto id = text(node, "id"), provider = text(node, "provider", "current");
    require(identifier(id) && by_id.emplace(id, &node).second, "Invalid or duplicate agent ID: " + id);
    require(identifier(provider) && (provider == "current" || !trim(text(node, "model")).empty()),
            "Select a model for " + id);
    require(text(node, "model").empty() || model_name(text(node, "model")), "Invalid model for " + id);
  }
  require(by_id.count(text(group, "root")), "Select a primary agent");
  std::set<std::string> visiting, done;
  std::function<void(std::string)> visit = [&](std::string id) {
    require(by_id.count(id), "Unknown agent: " + id);
    if (done.count(id))
      return;
    require(visiting.insert(id).second, "SubAgent cycle at " + id);
    if (auto children = by_id.at(id)->get("children"))
      for (auto &child : children->items)
        visit(child.str());
    visiting.erase(id);
    done.insert(id);
  };
  for (auto &entry : by_id)
    visit(entry.first);
  if (auto flows = group.get("workflows")) {
    require(flows->kind == J::Object && flows->fields.size() <= 16, "Expected up to 16 named workflows");
    for (auto &item : flows->fields)
      (void)compile_flow(group, item.first);
  }
}
