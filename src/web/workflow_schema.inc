// Compile references at save time. Unroll bounded sequences so runtime decisions
// never jump backwards and resume always has a single, stable cursor.
static J compile_flow(const J &group, const std::string &name) {
  const auto &flows = *group.get("workflows");
  J plan = arr();
  std::set<std::string> ids, stack;
  const J *lead = nullptr;
  for (auto &node : group.get("agents")->items)
    if (text(node, "id") == text(group, "root"))
      lead = &node;
  auto child = [&](const std::string &id) {
    auto list = lead ? lead->get("children") : nullptr;
    require(list && std::any_of(list->items.begin(), list->items.end(),
                                [&](const J &v) { return v.str() == id; }),
            "Workflow requires a direct child: " + id);
  };
  int count = 0;
  std::function<void(const J &, std::string, int)> expand;
  expand = [&](const J &steps, std::string prefix, int depth) {
    require(depth <= 8 && steps.kind == J::Array && !steps.items.empty(),
            "Missing steps or excessive workflow nesting");
    for (auto step : steps.items) {
      require(++count <= 64, "Workflow exceeds 64 expanded steps");
      auto id = text(step, "id"), type = text(step, "type");
      require(identifier(id) && !ids.count(prefix + id), "Invalid or repeated workflow step ID");
      std::set<std::string> keys = {"id", "type"};
      auto allow = [&](std::initializer_list<const char *> fields) {
        keys.insert(fields.begin(), fields.end());
      };
      auto ref = [&](J &value) {
        require(value.kind == J::String && identifier(value.str()) && ids.count(prefix + value.str()),
                "Expected a previous step ID");
        value = str(prefix + value.str());
      };
      if (type == "sequence" || type == "loop" || type == "subworkflow") {
        ids.insert(prefix + id);
        if (type == "subworkflow") {
          allow({"name"});
          auto sub = text(step, "name");
          require(flows.get(sub) && stack.insert(sub).second, "Missing or cyclic subworkflow");
          expand(*flows.get(sub), prefix + id + ".", depth + 1);
          stack.erase(sub);
        } else {
          allow({"steps"});
          if (type == "loop")
            allow({"count"});
          int repeats = type == "loop" ? plugin_integer(step, "count") : 1;
          require(repeats >= 1 && repeats <= 8, "Loop count must be 1-8");
          for (int n = 0; n < repeats; ++n)
            expand(field(step, "steps"), prefix + id + "." + std::to_string(n) + ".", depth + 1);
        }
        J alias =
            obj({{"id", str(prefix + id)}, {"type", str("alias")}, {"from", field(plan.items.back(), "id")}});
        plan.items.push_back(alias);
      } else {
        allow({"if"});
        if (type == "agent" || type == "parallel" || type == "join")
          allow({"inputs"});
        if (step.get("if")) {
          auto &test = step.fields["if"];
          require(test.kind == J::Object && test.fields.size() == 2 && test.get("equals"),
                  "Expected if.from and if.equals");
          ref(test.fields["from"]);
        }
        if (step.get("inputs")) {
          auto &inputs = step.fields["inputs"];
          require(inputs.kind == J::Array && inputs.items.size() <= 16, "Invalid inputs");
          for (auto &v : inputs.items)
            ref(v);
        }
        if (type == "agent") {
          allow({"agent", "prompt", "retry", "fallback"});
          child(text(step, "agent"));
          if (step.get("fallback"))
            child(text(step, "fallback"));
          if (step.get("retry")) {
            auto n = plugin_integer(step, "retry");
            require(n >= 0 && n <= 3, "Use 0-3 retries");
          }
        } else if (type == "parallel") {
          allow({"tasks"});
          auto tasks = field(step, "tasks");
          require(tasks.kind == J::Array && !tasks.items.empty() && tasks.items.size() <= 16,
                  "Use 1-16 tasks");
          for (auto &t : tasks.items) {
            child(text(t, "agent"));
            require(t.fields.size() == 2 && t.get("prompt") && t.get("prompt")->kind == J::String,
                    "Expected agent and prompt");
          }
        } else if (type == "tool") {
          allow({"tool", "arguments"});
          require(identifier(text(step, "tool")) && field(step, "arguments").kind == J::Object,
                  "Invalid workflow tool");
        } else if (type == "condition" || type == "switch") {
          allow({"from", "key"});
          ref(step.fields["from"]);
          require(identifier(text(step, "key")), "Expected structured output key");
          if (type == "condition") {
            allow({"equals"});
            require(step.get("equals"), "Expected condition.equals");
          } else {
            allow({"cases", "default"});
            require(field(step, "cases").kind == J::Object && step.get("default"),
                    "Expected switch cases and default");
          }
        } else if (type == "approval") {
          allow({"prompt"});
          require(!trim(text(step, "prompt")).empty(), "Missing approval prompt");
        } else if (type == "checkpoint") {
          allow({"pause"});
          if (step.get("pause"))
            (void)plugin_flag(step, "pause");
        } else
          require(type == "join", "Unknown workflow step: " + type);
        if (step.get("prompt"))
          require(field(step, "prompt").kind == J::String, "Invalid step prompt");
        ids.insert(prefix + id);
        step.fields["id"] = str(prefix + id);
        plan.items.push_back(step);
      }
      for (const auto &entry : step.fields)
        require(keys.count(entry.first), "Unexpected workflow field: " + entry.first);
    }
  };
  require(identifier(name) && flows.get(name), "Unknown workflow: " + name);
  stack.insert(name);
  expand(*flows.get(name), "", 1);
  return plan;
}
