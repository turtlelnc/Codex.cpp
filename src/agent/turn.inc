struct TurnState {
  explicit TurnState(bool design) : design_mode(design) {}
  std::string project_memory;
  bool plan_mode = false, design_mode;
  std::string goal;
  std::string personality;
  std::string last_assistant;
  std::vector<std::pair<std::string, std::string>> pending_mentions;
  std::vector<std::pair<std::string, std::string>> pending_images;

  void clear_draft() {
    last_assistant.clear();
    pending_mentions.clear();
    pending_images.clear();
  }
};

// References belong to the CLI session and remain valid across session switches.
struct TurnRunner {
  Options &opt;
  Session &session;
  ApiClient &api;
  ToolRouter &router;
  DesignReviewTool *design_review;
  std::optional<TuiRenderer> &tui;
  std::optional<FrontendBridge> &frontend;
  TurnState &conversation;
  std::string &err;
  isolated_plugin::ReadTool *&isolated_tool;
  int operator()(const std::string &prompt, bool review_only = false, bool continuing = false) {
    try {
      ManagedTurn managed(session, prompt, sandbox_name(review_only || conversation.plan_mode ?
        SandboxMode::ReadOnly : opt.policy.sandbox), continuing);
      bool builtin = false;
      auto result = plugin_call(
          "agent.turn",
          plugin_object({{"prompt", plugin_string(prompt)},
                         {"review_only", plugin_bool(review_only)},
                         {"continuing", plugin_bool(continuing)}}),
          [&](const Json &request, const plugin::Emit &) {
            if (managed.active() || builtin) throw std::runtime_error("Turn already dispatched");
            builtin = true;
            return plugin_object(
                {{"exit_code", plugin_number(builtin_run_turn(plugin_text(request, "prompt"),
                                                              plugin_flag(request, "review_only"),
                                                              plugin_flag(request, "continuing")))}});
          }, [&](const std::string &kind, const std::string &value) {
            if (builtin) throw std::runtime_error("Turn already dispatched");
            if (kind == "tick") {
              if (tui && busy_input && busy_input("", 0)) throw std::runtime_error("Interrupted");
              return;
            }
            if (kind == "activity") {
              auto payload = parse_json(value);
              if (payload && payload->kind == Json::Object) session.emit(EventKind::ModelActivity, value);
              return;
            }
            managed.delta(kind == "text" ? "model.delta" : kind == "reasoning" ? "model.reasoning.delta" : kind, value);
          });
      if (!builtin && (managed.active() || result.get("answer"))) {
        auto answer = plugin_text(result, "answer");
        managed.complete(answer);
        conversation.last_assistant = answer;
        conversation.pending_images.clear();
        conversation.pending_mentions.clear();
        if (tui) tui->stream_assistant(answer);
        else std::cout << answer << '\n';
        if (frontend && frontend->active)
          frontend->event("assistant.final", json_dump(plugin_object({{"text", plugin_string(answer)}})));
        return 0;
      }
      return plugin_integer(result, "exit_code");
    } catch (const std::exception &e) {
      session.emit(EventKind::Error, "{\"message\":\"" + json_escape(e.what()) + "\"}");
      if (tui) {
        tui->add_error(e.what());
        tui->render();
      } else
        std::cerr << "[plugin] " << e.what() << '\n';
      return 3;
    }
  }

private:
  int apply_steering() {
    bool added = false;
    if (frontend)
      for (const auto &item : frontend->steering) {
        if (!session.record_item("{\"role\":\"user\",\"content\":\"" + json_escape(item.second) + "\"}"))
          return -1;
        session.append_transcript("\n[user steering]\n" + item.second + "\n");
        added = true;
      }
    if (frontend)
      frontend->steering.clear();
    if (tui)
      for (const auto &message : tui->take_steering()) {
        if (!session.record_item("{\"role\":\"user\",\"content\":\"" + json_escape(message) + "\"}")) {
          err = "could not save steering message";
          return -1;
        }
        session.append_transcript("\n[user steering]\n" + message + "\n");
        tui->add_user(message);
        added = true;
      }
    return added ? 1 : 0;
  }

  size_t prepare_request(const std::string &request_tools, const std::string &turn_instructions,
                         bool delivery_reminder, std::string &request_input) {
    std::vector<std::string> input;
    if (api.style == ApiStyle::Responses) {
      input = responses_history(session);
      append_design_delivery_reminder(input, delivery_reminder, false);
    } else {
      input = chat_history(
          session, turn_instructions,
          (request_tools != "[]" ||
           (opt.carry_reasoning
                ? *opt.carry_reasoning
                : native_web::flag(native_web::load_preferences(own_auth_path().parent_path(), opt.root),
                                   "carry_reasoning"))));
      append_design_delivery_reminder(input, delivery_reminder, true);
    }
    request_input = join_json_array(input);
    return estimate_tokens(request_input) + estimate_tokens(request_tools) +
           (api.style == ApiStyle::Responses ? estimate_tokens(turn_instructions) : 0) + 256;
  }

  int builtin_run_turn(const std::string &raw_prompt, bool review_only = false, bool continuing = false) {
    std::string user_prompt = trim(raw_prompt);
    if (user_prompt.empty())
      return 0;
    agent_group::Workflow group(api, router, session, opt, tui);
    group.prepare = [&](const FunctionCall &c, const RuntimePolicy &turn_policy) {
      if (isolated_tool && c.name == isolated_tool->name()) {
        isolated_tool->permissions.set_session(session.id);
        isolated_tool->prompt = {};
        if (opt.json && opt.web_plugin_approval && !opt.no_tools)
          isolated_tool->prompt = [this, c](const std::string &identity, const fs::path &root,
                                      const fs::path &file, const fs::path &) {
            const auto args =
                json_dump(plugin_object({{"permission", plugin_string("file.read")},
                                         {"plugin_sha256", plugin_string(identity)},
                                         {"path", plugin_string((root / file).u8string())}}));
            session.emit(EventKind::ApprovalRequested,
                         "{\"tool\":\"" + json_escape(c.name) + "\",\"call_id\":\"" +
                             json_escape(c.call_id) + "\",\"arguments\":\"" + json_escape(args) + "\"}");
            const bool allowed = approve("Plugin file.read: " + args);
            session.emit(EventKind::ApprovalDecision,
                         std::string("{\"approved\":") + (allowed ? "true}" : "false}"));
            return allowed ? plugin_permissions::Decision::Once : plugin_permissions::Decision::Deny;
          };
        else if (tui && !frontend && turn_policy.approval == ApprovalPolicy::OnRequest)
          isolated_tool->prompt = [this, c](const std::string &identity, const fs::path &root,
                                      const fs::path &file, const fs::path &directory) {
            using plugin_permissions::Decision;
            const auto body = "Plugin SHA-256 " + identity + "\nRead file " +
                              safe_terminal_text(json_escape((root / file).u8string())) +
                              "\nDirectory scope " +
                              safe_terminal_text(json_escape((root / directory).u8string()));
            const int choice = tui->settings_menu(
                "Plugin file.read permission", body,
                {"Deny", "Allow once", "Allow file this session", "Allow directory this session",
                 "Always allow this file", "Always allow this directory"},
                true);
            if (choice < 1 || choice > 5)
              return Decision::Deny;
            return static_cast<Decision>(choice);
          };
      }
    };

    auto &lead = group.agents[group.root];
    struct RestoreClient {
      ApiClient &active, &original;
      ~RestoreClient() { active = std::move(original); }
    } restore{api, group.current};
    api = group.client(lead);
    const auto request_tools = group.specs(lead, api.style == ApiStyle::ChatCompletions);
    std::string plugin_turn_status = "error";
    struct PluginTurnScope {
      const fs::path &root;
      std::string &status;
      Session &session;
      bool started = false, finished = false;
      void complete(const std::string &payload) {
        session.emit(EventKind::TurnCompleted, payload);
        finished = true;
      }
      ~PluginTurnScope() {
        if (started && !finished) {
          try {
            complete("{\"status\":\"" + status + "\"}");
          } catch (...) {
          }
        }
        plugins.event("turn.completed", root, "",
                      status == "completed"     ? 0
                      : status == "interrupted" ? 130
                      : status == "max_steps"   ? 4
                                                : 3,
                      status);
      }
    } plugin_turn_scope{opt.root, plugin_turn_status, session};
    BusyInputScope input_scope(frontend, tui);
    const auto pending = session.pending_turn();
    RuntimePolicy turn_policy = opt.policy;
    if (conversation.plan_mode || review_only)
      turn_policy.sandbox = SandboxMode::ReadOnly;
    if (continuing && pending.second == "read-only")
      turn_policy.sandbox = SandboxMode::ReadOnly;
    if (conversation.design_mode && turn_policy.can_write() && !group.allowed(lead, "design_review"))
      throw std::runtime_error("Writable Design mode requires design_review. Enable it for the group "
                               "and primary agent or use read-only Design planning.");
    const bool workflow = user_prompt.rfind("/workflow ",0)==0;
    if(workflow && (group.root.empty() || continuing || conversation.design_mode || review_only ||
        !conversation.pending_images.empty() || !conversation.pending_mentions.empty()))
      throw std::runtime_error("Workflows require enabled SubAgent and a standalone text task outside Design mode");
    if (!session.close_unconfirmed_calls()) {
      std::cerr << "cannot save interrupted tool results\n";
      return 3;
    }
    if (!conversation.pending_mentions.empty()) {
      user_prompt += "\n\nMentioned file context:";
      for (const auto &[path, content] : conversation.pending_mentions)
        user_prompt += "\n\n--- " + path + " ---\n" + content;
      conversation.pending_mentions.clear();
    }
    if (tui) {
      tui->add_user(trim(raw_prompt));
      tui->render("working...");
    }
    std::ostringstream start;
    start << "Workspace root: " << opt.root.string() << "\n"
          << "Sandbox policy: " << sandbox_name(opt.policy.sandbox) << "\n"
          << "User task:\n"
          << user_prompt << "\n";
    if (!continuing) {
      if (session.transcript.empty())
        session.append_transcript(start.str());
      else
        session.append_transcript("\n[resumed user turn]\n" + user_prompt + "\n");
    }
    design_review->rounds = 0;
    design_review->skipped = false;
    design_review->pending = false;
    design_review->enabled = false;
    design_review->enabled = conversation.design_mode && turn_policy.can_write();
    PromptBuilder prompt_builder{opt.root,
                                 turn_policy,
                                 api,
                                 conversation.plan_mode,
                                 conversation.personality,
                                 conversation.goal,
                                 conversation.project_memory,
                                 conversation.design_mode};
    PromptBundle prompt_bundle = prompt_builder.build();
    std::string turn_instructions = prompt_bundle.developer_instructions;
    if (!group.root.empty())
      turn_instructions += "\n" + group.instructions(lead);
    if (review_only)
      turn_instructions += "\n\n# Review\nInspect changes and report actionable issues with file locations. "
                           "Do not edit files.";
    const std::string text_content = prompt_bundle.contextual_user_prefix + "\n\n" + user_prompt;
    std::string user_item;
    if (conversation.pending_images.empty())
      user_item = "{\"role\":\"user\",\"content\":\"" + json_escape(text_content) + "\"}";
    else {
      user_item = "{\"role\":\"user\",\"content\":[{\"type\":\"input_text\",\"text\":\"" +
                  json_escape(text_content) + "\"}";
      for (const auto &[path, url] : conversation.pending_images) {
        (void)path;
        user_item += ",{\"type\":\"input_image\",\"image_url\":\"" + json_escape(url) + "\"}";
      }
      user_item += "]}";
    }
    if (!continuing && !session.record_item(user_item)) {
      err = "could not save user message";
      if (tui) {
        tui->add_error(err);
        tui->render();
      } else
        std::cerr << "[error] " << err << '\n';
      return 3;
    }
    plugins.event("turn.started", opt.root);
    session.emit(EventKind::TurnStarted, "{\"task\":\"" + json_escape(user_prompt) + "\",\"sandbox\":\"" +
                                             sandbox_name(turn_policy.sandbox) + "\"}");
    plugin_turn_scope.started = true;
    conversation.pending_images.clear();
    if (workflow) {
      agent_group::FlowRun flow{group, turn_policy, lead, {}};
      std::string answer;
      try {
        answer = flow.run(user_prompt);
      } catch (const agent_group::FlowRun::Interrupted &) {
        plugin_turn_status = "interrupted";
        return 130;
      }
      if (!session.record_item(json_dump(plugin_object(
              {{"role", plugin_string("assistant")}, {"content", plugin_string(answer)}}))) ||
          !session.append_transcript("\n[assistant final]\n" + answer + "\n"))
        throw std::runtime_error("Cannot save workflow result");
      conversation.last_assistant = answer;
      if (tui)
        tui->stream_assistant(answer);
      else
        std::cout << answer << '\n';
      if (frontend && frontend->active)
        frontend->event("assistant.final", json_dump(plugin_object({{"text", plugin_string(answer)}})));
      plugin_turn_status = "completed";
      plugin_turn_scope.complete(R"({"status":"completed"})");
      return 0;
    }
    for (uint64_t step = 1; !opt.agent_budget.max_steps || step <= *opt.agent_budget.max_steps; ++step) {
#if !defined(_WIN32)
      if (tui_interrupt_requested) {
        plugin_turn_status = "interrupted";
        return 130;
      }
#endif
      if (apply_steering() < 0)
        return 3;
      const bool delivery_reminder =
          conversation.design_mode &&
          (!turn_policy.can_write() ||
           (!design_review->pending && (design_review->rounds || design_review->skipped)));
      const ContextBudget context_budget{api.context_window, api.output_reserve};
      std::string request_input;
      if (prepare_request(request_tools, turn_instructions, delivery_reminder, request_input) >
          context_budget.input()) {
        const size_t overhead = estimate_tokens(turn_instructions) + estimate_tokens(request_tools) + 512;
        if (overhead + 1024 >= context_budget.input())
          err = "System instructions and tools exceed the configured model context budget";
        else if (compact_session(session, api, err, context_budget.input() - overhead) &&
                 prepare_request(request_tools, turn_instructions, delivery_reminder, request_input) <=
                     context_budget.input())
          err.clear();
        else if (err.empty())
          err = "Current request still exceeds the configured model context budget; input remains saved";
        if (!err.empty()) {
          session.emit(EventKind::Error, "{\"message\":\"" + json_escape(err) + "\"}");
          if (tui) {
            tui->add_error(err);
            tui->render();
          } else
            std::cerr << "[error] " << err << '\n';
          return 3;
        }
      }
      api.on_activity = [this](const std::string &payload) {
        session.emit(EventKind::ModelActivity, payload);
      };
      std::optional<ApiResponse> response;
      std::string streamed_reasoning;
      bool reasoning_received = false;
      auto show_reasoning = [&](const std::string &delta) {
        reasoning_received = true;
        if (delta.empty())
          return;
        streamed_reasoning += delta;
        session.emit(EventKind::ModelReasoningDelta, "{\"text\":\"" + json_escape(delta) + "\"}");
      };
      std::string streamed_text;
      auto show_delta = [&](const std::string &delta) {
        streamed_text += delta;
        if (frontend && frontend->active) {
          frontend->event("model.delta", "{\"text\":\"" + json_escape(delta) + "\"}");
          frontend->pump();
        }
        if (opt.json) {
          session.emit(EventKind::ModelDelta, "{\"text\":\"" + json_escape(delta) + "\"}");
          return;
        }
        if (tui)
          tui->append_assistant_delta(delta);
        else {
          if (streamed_text.size() == delta.size())
            std::cout << "[assistant]\n";
          std::cout << delta << std::flush;
        }
      };

      auto update_elapsed = [&]() {
        if (frontend && frontend->active)
          frontend->pump();
        if (tui)
          tui->render("working...");
      };
      if (api.style == ApiStyle::Responses) {
        response = api.call_responses(turn_instructions, request_input, request_tools, err, std::nullopt,
                                      show_delta, update_elapsed, bool(tui), show_reasoning);
      } else {
        response = api.call_chat(request_input, request_tools, err, show_delta, update_elapsed, bool(tui),
                                 show_reasoning);
      }
      auto save_reasoning = [&](bool replay) {
        return !reasoning_received ||
               session.record_item("{\"type\":\"codex_reasoning\",\"format\":\"" +
                                   std::string(api.style == ApiStyle::ChatCompletions ? "chat" : "responses") +
                                   "\",\"text\":\"" + json_escape(streamed_reasoning) +
                                   (replay ? "\"}" : "\",\"replay\":false}"));
      };
#if !defined(_WIN32)
      if (tui_interrupt_requested) {
        save_reasoning(false);
        plugin_turn_status = "interrupted";
        return 130;
      }
#endif
      if (!response) {
        save_reasoning(false);
        if (!opt.json && !tui && !streamed_text.empty())
          std::cout << '\n';
        if (err == "Interrupted by Esc") {
          session.append_transcript("\n[turn interrupted by user]\n");
          plugin_turn_status = "interrupted";
          plugin_turn_scope.complete("{\"status\":\"interrupted\"}");
          if (tui) {
            if (!streamed_text.empty())
              tui->finish_assistant_stream(streamed_text);
            tui->add_system("Interrupted.");
            tui->render();
          } else if (!opt.json)
            std::cout << "[interrupted]\n";
          return 0;
        }
        session.emit(EventKind::Error, "{\"message\":\"" + json_escape(err) + "\"}");
        if (tui) {
          tui->add_error(err);
          tui->render();
        } else {
          std::cerr << "[error] " << err << '\n';
        }
        return 3;
      }
      agent_group::validate_calls(*response);
      if (opt.no_tools && !response->calls.empty()) {
        save_reasoning(false);
        session.emit(EventKind::Error, R"({"message":"Tool call refused: tools are disabled"})");
        return 3;
      }
      if (!save_reasoning(!response->calls.empty() || (response->text && !trim(*response->text).empty()))) {
        err = "could not save reasoning";
        return 3;
      }
      session.emit(EventKind::ModelOutput, "{\"step\":" + std::to_string(step) + ",\"response_id\":\"" +
                                               json_escape(response->id) + "\",\"text\":\"" +
                                               json_escape(response->text.value_or("")) + "\"}");
      if (!response->calls.empty()) {
        if (!streamed_text.empty() && !opt.json) {
          if (tui)
            tui->finish_assistant_stream(streamed_text);
          else
            std::cout << '\n';
        }
        if (response->text && (!response->text->empty() || api.style == ApiStyle::ChatCompletions) &&
            !session.record_item("{\"role\":\"assistant\",\"content\":\"" + json_escape(*response->text) +
                                 "\"}")) {
          err = "could not save assistant tool preamble";
          return 3;
        }
        for (const auto &c : response->calls)
          if (!session.record_item("{\"type\":\"function_call\",\"call_id\":\"" + json_escape(c.call_id) +
                                   "\",\"name\":\"" + json_escape(c.name) + "\",\"arguments\":\"" +
                                   json_escape(c.arguments) + "\"}")) {
            err = "could not save tool call";
            return 3;
          }
        std::vector<std::string> tool_observations;
        auto save_observations = [&]() {
          for (const auto &observation : tool_observations)
            if (!session.record_item(observation)) {
              err = "could not save tool images";
              return false;
            }
          tool_observations.clear();
          return true;
        };
        for (const FunctionCall &c : response->calls) {
          session.emit(EventKind::ToolRequested, "{\"step\":" + std::to_string(step) + ",\"tool\":\"" +
                                                     json_escape(c.name) + "\",\"call_id\":\"" +
                                                     json_escape(c.call_id) + "\"}");
          if (!opt.json) {
            if (tui) {
              tui->add_tool(c.name, c.arguments);
              if (c.name == "apply_patch") {
                auto p = json_string_field(c.arguments, "patch");
                if (p)
                  tui->add_diff(*p);
              }
              tui->render("running tool...");
            } else
              std::cout << "[tool " << step << "] " << c.name << '\n';
          }
          ToolResult r = group.execute(lead, c, turn_policy);
#if !defined(_WIN32)
          if (tui_interrupt_requested) {
            plugin_turn_status = "interrupted";
            return 130;
          }
#endif
          if (r.exit_code == 130 && r.output.find("Interrupted by Esc") != std::string::npos) {
            session.append_transcript(format_tool_history(c, r) + "\n[turn interrupted by user]\n");
            session.record_item("{\"type\":\"function_call_output\",\"call_id\":\"" + json_escape(c.call_id) +
                                "\",\"output\":\"Interrupted by user\"}");
            bool remaining = false;
            for (const auto &later : response->calls) {
              if (&later == &c) {
                remaining = true;
                continue;
              }
              if (remaining)
                session.record_item("{\"type\":\"function_call_output\",\"call_id\":\"" +
                                    json_escape(later.call_id) +
                                    "\",\"output\":\"Cancelled after interruption\"}");
            }
            if (!save_observations())
              return 3;
            plugin_turn_status = "interrupted";
            plugin_turn_scope.complete("{\"status\":\"interrupted\"}");
            if (tui) {
              tui->add_system("Interrupted.");
              tui->render();
            } else if (!opt.json)
              std::cout << "[interrupted]\n";
            return 0;
          }
          if (!opt.json && !r.output.empty()) {
            std::string shown =
                r.output.size() > 1000 ? r.output.substr(0, 1000) + "\n[output truncated in UI]" : r.output;
            if (tui) {
              tui->add_tool_output(shown);
              tui->render("working...");
            } else {
              std::cout << shown;
              if (shown.back() != '\n')
                std::cout << '\n';
            }
          }
          plugins.event("tool.completed", opt.root, c.name, r.exit_code);
          session.append_transcript(format_tool_history(c, r));
          if (!session.record_item("{\"type\":\"function_call_output\",\"call_id\":\"" +
                                   json_escape(c.call_id) + "\",\"output\":\"" + json_escape(r.output) +
                                   "\"}")) {
            err = "could not save tool result";
            return 3;
          }
          append_tool_images(tool_observations, c, r);
        }
        if (!save_observations())
          return 3;
        continue;
      }
      if (design_review->enabled &&
          ((!design_review->rounds && !design_review->skipped) || design_review->pending)) {
        if (!streamed_text.empty() && !opt.json) {
          if (tui)
            tui->finish_assistant_stream(streamed_text);
          else
            std::cout << '\n';
        }
        if (response->text)
          session.record_item("{\"role\":\"assistant\",\"content\":\"" + json_escape(*response->text) +
                              "\"}");
        if (!session.record_item(
                R"({"role":"user","content":"Before delivering Design work, call design_review: decision=review with the task and relevant source paths. Only simple text/color changes or no deliverable changes may use decision=skip with a specific reason and empty paths. Do not skip review for interaction, state or accessibility changes. Source review is supplementary; before delivery test the actual primary workflow with available browser/computer tools, including final-result visibility and restart, or explicitly report the workflow unverified and explain the tool limitation."})"))
          return 3;
        continue;
      }
      if (response->text && !trim(*response->text).empty()) {
        const std::string answer = trim(*response->text);
        conversation.last_assistant = answer;
        session.append_transcript("\n[assistant final]\n" + answer + "\n");
        if (!session.record_item("{\"role\":\"assistant\",\"content\":\"" + json_escape(*response->text) + "\"}")) {
          err = "could not save assistant response";
          return 3;
        }
        if (!opt.json) {
          if (tui)
            tui->stream_assistant(answer);
          else if (streamed_text.empty())
            std::cout << "[assistant]\n" << answer << '\n';
          else {
            if (trim(streamed_text) != answer)
              std::cout << "\n[assistant final]\n" << answer;
            std::cout << '\n';
          }
        } else
          std::cout << answer << '\n';
        if (frontend && frontend->active)
          frontend->event("assistant.final", "{\"text\":\"" + json_escape(answer) + "\"}");
        const int steering = apply_steering();
        if (steering < 0)
          return 3;
        if (steering > 0)
          continue;
        plugin_turn_status = "completed";
        plugin_turn_scope.complete("{\"status\":\"completed\",\"steps\":" + std::to_string(step) + "}");
        return 0;
      }
      session.append_transcript("\n[system]\nModel returned neither text nor a function call.\n");
    }
    plugin_turn_status = "max_steps";
    plugin_turn_scope.complete("{\"status\":\"max_steps\"}");
    if (tui) {
      tui->add_error("stopped after maximum agent steps");
      tui->render();
    } else {
      std::cerr << "[error] stopped after maximum agent steps\n";
    }
    return 4;
  }
};
