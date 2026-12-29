// ---------- policy ----------
enum class ApprovalPolicy { OnRequest, Never };
enum class SandboxMode { ReadOnly, WorkspaceWrite, DangerFullAccess };
static const char *sandbox_name(SandboxMode m) {
  switch (m) {
  case SandboxMode::ReadOnly:
    return "read-only";
  case SandboxMode::WorkspaceWrite:
    return "workspace-write";
  case SandboxMode::DangerFullAccess:
    return "danger-full-access";
  }
  return "unknown";
}
struct RuntimePolicy {
  ApprovalPolicy approval = ApprovalPolicy::OnRequest;
  SandboxMode sandbox = SandboxMode::WorkspaceWrite;
  bool can_write() const { return sandbox != SandboxMode::ReadOnly; }
  bool shell_allowed() const { return true; }
  bool needs_shell_approval() const {
    return approval == ApprovalPolicy::OnRequest && sandbox == SandboxMode::WorkspaceWrite;
  }
  bool needs_write_approval() const {
    return approval == ApprovalPolicy::OnRequest && sandbox != SandboxMode::DangerFullAccess;
  }
};
static bool approve(const std::string &action, bool default_yes = false) {
  std::cerr << "Approval required: " << action << (default_yes ? " [Y/n] " : " [y/N] ") << std::flush;
  std::string s;
  std::getline(std::cin, s);
  s = trim(s);
  if (s.empty())
    return default_yes;
  return s == "y" || s == "Y" || s == "yes" || s == "YES";
}
