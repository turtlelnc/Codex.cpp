bool CliSession::load_catalog(bool force) {
  if (catalog_loaded && !force)
    return !model_catalog.empty();
  if (tui)
    tui->render("loading models...");
  std::string e;
  auto models = read_models(api, e);
  if (tui)
    tui->render();
  if (models) {
    model_catalog = std::move(*models);
    catalog_loaded = true;
    model_err.clear();
    return true;
  }
  model_err = e;
  return !model_catalog.empty();
}
std::string CliSession::pin_text() {
  std::ostringstream pin;
  pin << "session " << session.id << "  ·  approval "
      << (opt.policy.approval == ApprovalPolicy::Never ? "never" : "on-request")
      << (conversation.plan_mode ? "  ·  plan mode" : "") << "\nestimated context "
      << session.estimated_tokens << " tokens / " << session.items.size() << " items" << "  ·  workspace "
      << opt.root.string();
  if (!conversation.goal.empty())
    pin << "\ngoal " << conversation.goal;
  if (!quota_error.empty())
    pin << "\nQuota query failed: " << quota_error;
  if (!quota_updated.empty())
    pin << "\nQuota snapshot updated " << quota_updated << (quota_error.empty() ? "" : " (stale)");
  if (!quota_report.empty()) {
    std::string q = quota_report;
    while (!q.empty() && q.back() == '\n')
      q.pop_back();
    pin << "\n" << q;
  }
  return pin.str();
}
void CliSession::accept_quota(QuotaResult result) {
  quota_error = std::move(result.second);
  if (result.first) {
    quota_brief = result.first->brief;
    quota_report = result.first->report;
    quota_updated = now_iso8601();
    quota_error.clear();
  }
  if (tui)
    tui->set_quota_brief(quota_error.empty()   ? quota_brief
                         : quota_brief.empty() ? "unavailable"
                                               : "stale " + quota_brief);
}
// Detached packaged tasks own their state: quitting never waits for the HTTP request.
void CliSession::refresh_bar(bool allow_quota) {
  if (!tui)
    return;
  tui->set_context_usage(session.estimated_tokens,
                         ContextBudget{api.context_window, api.output_reserve}.input());
  if (quota_job.valid() && quota_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    try {
      accept_quota(quota_job.get());
    } catch (...) {
      accept_quota({{}, "Background query failed"});
    }
  }
  if (allow_quota && api.chatgpt_auth && !quota_job.valid() &&
      (!quota_tried || std::chrono::steady_clock::now() - quota_at >= std::chrono::minutes(2))) {
    quota_tried = true;
    quota_at = std::chrono::steady_clock::now();
    std::packaged_task<QuotaResult()> job([] {
      std::string err;
      auto q = read_codex_quota(err, false);
      return QuotaResult{std::move(q), std::move(err)};
    });
    quota_job = job.get_future();
    std::thread(std::move(job)).detach();
  }
  if (tui->pinned_status())
    tui->set_pinned_status(pin_text());
  if (quota_status_visible)
    tui->set_status_details(pin_text());
}
void CliSession::reset_provider_cache() {
  // Dropping a detached task's future prevents an old quota result appearing later.
  quota_job = std::future<QuotaResult>{};
  quota_brief.clear();
  quota_report.clear();
  quota_error.clear();
  quota_updated.clear();
  quota_tried = false;
  quota_status_visible = false;
  model_catalog.clear();
  catalog_loaded = false;
  model_err.clear();
}
