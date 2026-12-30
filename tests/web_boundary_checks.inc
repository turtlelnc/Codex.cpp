// Exercise the actual hosted authorization/serialization boundary with injected
// device-login events. No OAuth request, real code, Git child or model is used.
static int web_boundary_checks(const fs::path& input,const std::string& subset){
  using namespace native_web;
  try{
    const auto root=fs::absolute(input);private_dir(root);
    host_env("CODEX_CPP_CONTEXT_WINDOW","16384");host_env("CODEX_CPP_OUTPUT_RESERVE","2048");
    char name[]="boundary-test";char* args[]={name,nullptr};std::string why;
    auto parsed=parse_options(1,args,why);require(bool(parsed),why);Options initial=*parsed;
    if(subset=="all"||subset=="access"){
      const auto broken = root / "startup-recovery";
      private_dir(broken);
      atomic_save(broken / "server.json", arr());
      bool invalid = false;
      try { HostedService rejected(broken, initial); }
      catch (const std::runtime_error &) { invalid = true; }
      require(invalid, "Malformed server state accepted");
      atomic_save(broken / "server.json", obj());
      { HostedService recovered(broken, initial); }
#if !defined(_WIN32)
      int pair[2];
      require(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "Cannot create socket fixture");
      ScopedSocket sender(pair[0]), receiver(pair[1]);
      ScopedSocket high(::fcntl(receiver.fd, F_DUPFD, FD_SETSIZE));
      const auto input = high.fd == invalid_socket ? receiver.fd : high.fd;
      require(!socket_readable(input, 0) && send_all(sender.fd, "x") && socket_readable(input, 1000),
              "HTTP socket readiness check failed");
#endif
      HostedService service(root/"hosted",initial);service.binary=executable(name);
      for(const auto& user:{"owner","member","outsider"})service.add_user(user);
      service.database.fields["projects"].fields["fixture"]=obj({{"owner",str("owner")},{"members",arr({str("owner"),str("member")})}});
      auto shared=service.app("owner","fixture",false);
      // Snapshot dispatch does not operate on Git. A fixture marker avoids
      // invoking repository initialization unrelated to authorization.
      for(const auto& user:{"owner","member"})for(bool personal:{false,true}){
        auto repository=service.repository(user,"fixture",personal);std::ofstream(repository/"HEAD")<<"fixture\n";
      }
      auto request=[&](const std::string& scope,const std::optional<std::string>& since){auto message=obj({{"op",str("snapshot")},{"project",str("fixture")},{"scope",str(scope)}});if(since)message.fields["since"]=str(*since);return message;};
      auto public_event=obj({{"type",str("model.delta")},{"payload",obj({{"text",str("PUBLIC_PROGRESS")}})}});
      shared->busy=true;shared->events=arr({public_event});
      const auto member_base=service.dispatch("member",request("shared",std::string()));
      shared->events.items.push_back(obj({{"type",str("login.notice")},{"payload",obj({{"text",str("DEVICE_CODE_OWNER_SECRET_1")}})}}));
      auto assert_private=[&](const J& value){auto raw=json_dump(value);require(raw.find("login.notice")==std::string::npos&&raw.find("DEVICE_CODE_")==std::string::npos,"Member received creator login information");};
      assert_private(service.dispatch("member",request("shared",std::nullopt)));
      auto delta=service.dispatch("member",request("shared",text(member_base,"revision")));
      require(flag(delta,"partial"),"Expected a negotiated member delta");assert_private(delta);
      for(int i=2;i<=20;++i){shared->events.items.push_back(obj({{"type",str("login.notice")},{"payload",obj({{"text",str("DEVICE_CODE_OWNER_SECRET_"+std::to_string(i))}})}}));
        shared->events.items.push_back(public_event);
        auto next=service.dispatch("member",request("shared",text(delta,"revision")));assert_private(next);delta=next;
        auto owner=service.dispatch("owner",request("shared",std::string()));require(json_dump(owner).find("DEVICE_CODE_OWNER_SECRET_")!=std::string::npos,"Creator cannot see their login notice");
        // Even reusing the other viewer's revision must use the caller's view.
        assert_private(service.dispatch("member",request("shared",text(owner,"revision"))));
        auto owner_delta=service.dispatch("owner",request("shared",text(delta,"revision")));require(json_dump(owner_delta).find("DEVICE_CODE_OWNER_SECRET_")!=std::string::npos,"Creator delta lost authorized login notice");
      }
      assert_private(service.dispatch("member",request("shared",std::string("expired-view"))));
      auto private_app=service.app("member","fixture",true);private_app->events=arr({obj({{"type",str("login.notice")},{"payload",obj({{"text",str("DEVICE_CODE_PERSONAL_SECRET")}})}})});
      require(json_dump(service.dispatch("member",request("personal",std::string()))).find("DEVICE_CODE_PERSONAL_SECRET")!=std::string::npos,"Member cannot see their own personal login");
      require(json_dump(service.dispatch("owner",request("personal",std::string()))).find("DEVICE_CODE_PERSONAL_SECRET")==std::string::npos,"Creator received another user's personal login");
      bool denied=false;try{service.dispatch("outsider",request("shared",std::string()));}catch(const std::exception&){denied=true;}require(denied,"Nonmember snapshot was allowed");shared->busy=false;
      std::cout<<"PASS creator/member/nonmember full and delta login privacy, polling, cross-view revisions, stale bases and personal isolation\n";
    }
    if(subset=="all"||subset=="budget"){
      auto workspace=root/"provider-workspace",home=root/"provider-home";fs::create_directories(workspace);
      auto verify=[&](App& app,size_t window,size_t output){require(app.options.agent_budget.context_window==window&&app.options.agent_budget.output_reserve==output,"Provider change lost deployment context budget");auto argv=app.agent_args();for(const auto& setting:{std::make_pair("--context-window",window),std::make_pair("--output-reserve",output)}){auto found=std::find(argv.begin(),argv.end(),setting.first);require(found!=argv.end()&&found+1!=argv.end()&&*(found+1)==std::to_string(setting.second),"Agent child received the wrong context budget");}};
      initial.agent_budget.max_steps = std::nullopt;
      auto verify_steps = [&](App& app, const std::string& actor, const std::string& expected) {
        auto preference = text(app.rpc(obj({{"op",str("preferences")}}), true, actor), "max_steps");
        auto argv = app.agent_args(preference);
        auto steps = std::find(argv.begin(), argv.end(), "--max-steps");
        require(steps != argv.end() && steps + 1 != argv.end() && *(steps + 1) == expected,
                "Agent child received the wrong step limit");
        require(std::count(argv.begin(), argv.end(), "--max-steps") == 1,
                "Agent child received duplicate step limits");
        require((std::find(argv.begin(), argv.end(), "--no-tools") != argv.end()) == app.suggestion_mode,
                "Unexpected tools policy for Agent budget");
      };
      // Block state replacement, then confirm the exact request can be retried
      // after the underlying failure is removed.
      {
        App app(workspace, executable(name), root/"failed-start-home", initial, true);
        const auto request = obj({{"op",str("send")},{"text",str("retry fixture")},{"request_id",str("retry-fixture")}});
        app.task_owner = "previous-owner";
        app.task_controls.fields["previous-task"] = obj({{"retry", boolean(true)}});
        const auto state_path = app.state_path;
        app.state_path = state_path/"unwritable";
        fs::create_directories(app.state_path);
        bool rejected = false;
        try { app.rpc(request); } catch (const std::exception&) { rejected = true; }
        require(rejected && !app.busy && app.messages.items.empty() && !app.submissions.get("retry-fixture"),
                "Failed startup persistence left a task or duplicate request behind");
        for (const auto &entry : fs::directory_iterator(state_path))
          require(entry.path() == app.state_path, "Failed launch left a temporary state file");
        app.state_path = state_path;
        fs::remove_all(state_path);
        app.binary = workspace/"missing-agent";
        rejected = false;
        try { app.rpc(request); } catch (const std::exception&) { rejected = true; }
        require(rejected && !app.busy && !app.submissions.get("retry-fixture"),
                "Missing executable consumed the request ID");
        std::ofstream(app.binary) << "not executable";
        rejected = false;
        try { app.rpc(request); } catch (const std::exception&) { rejected = true; }
        require(rejected && !app.busy && !app.submissions.get("retry-fixture") &&
                !field(read_json(app.state_path), "submissions", obj()).get("retry-fixture"),
                "Failed child launch consumed the request ID");
        require(app.task_channel.empty() && app.task_owner == "previous-owner" &&
                    flag(field(app.task_controls, "previous-task"), "retry"),
                "Rejected launch replaced task control state");
#if !defined(_WIN32)
        app.binary = "/usr/bin/true";
        auto retry = app.rpc(request);
        require(flag(retry,"submitted") && !flag(retry,"duplicate"), "Failed request could not be retried");
        app.finish();
        require(app.task_controls.fields.empty() && app.task_channel.empty(),
                "Successful retry did not reset task control state");
#endif
        auto argv = app.agent_args("", false);
        require(std::find(argv.begin(), argv.end(), "auto") != argv.end() && !app.options.carry_reasoning,
                "Request-specific reasoning changed the startup defaults");
      }
      std::string id;
      {
        App app(workspace,executable(name),home,initial,false);verify(app,16384,2048);
        app.rpc(obj({{"op",str("preferences_save")},{"max_steps",str("7")}}), true, "owner");
        verify_steps(app, "owner", "7");
        verify_steps(app, "member", "unlimited");
        auto saved=app.rpc(obj({{"op",str("provider_save")},{"name",str("fixture")},{"base_url",str("http://127.0.0.1:9")},{"api",str("chat")},{"models",arr({str("fixture")})}}));id=text(saved,"id");
        app.rpc(obj({{"op",str("provider_use")},{"id",str(id)}}));verify(app,16384,2048);
        app.use_provider("codex");verify(app,16384,2048);app.use_provider(id);verify(app,16384,2048);
        verify_steps(app, "owner", "7");
        verify_steps(app, "member", "unlimited");
        app.suggestion_mode = true;
        verify_steps(app, "owner", "1");
        verify_steps(app, "member", "1");
      }
      {App restarted(workspace,executable(name),home,initial,false);require(restarted.active==id,"Saved provider not restored");verify(restarted,16384,2048);verify_steps(restarted,"owner","7");verify_steps(restarted,"member","unlimited");restarted.rpc(obj({{"op",str("provider_delete")},{"id",str(id)}}));verify(restarted,16384,2048);}
      {auto explicit_options=initial;explicit_options.agent_budget.context_window=32768;explicit_options.agent_budget.output_reserve=4096;App app(workspace,executable(name),root/"explicit-home",explicit_options,true);verify(app,32768,4096);app.use_provider("codex");verify(app,32768,4096);}
      std::cout<<"PASS Agent budgets through provider switches/restart, actor preferences, context defaults, and one-step suggestions\n";
    }
    return 0;
  }catch(const std::exception& e){std::cerr<<"Web boundary regression: "<<e.what()<<'\n';return 2;}
}
