struct Child {
#if defined(_WIN32)
  HANDLE process = nullptr, input = nullptr, output = nullptr, job = nullptr;
#else
  pid_t pid = -1;
  int input = -1, output = -1;
#endif
  int status = -1;
  bool ended = false;
  ~Child() { terminate(); }
  void start(std::vector<std::string> args, const std::map<std::string, std::string> &extra = {}) {
    require(!args.empty(), "Missing subprocess command");
    std::map<std::string, std::string> vars;
#if defined(_WIN32)
    LPWCH raw = GetEnvironmentStringsW();
    for (auto p = raw; *p; p += wcslen(p) + 1) {
      std::wstring item(p);
      auto n = item.find(L'=');
      if (n != std::wstring::npos && n)
        vars[fs::path(item.substr(0, n)).u8string()] = fs::path(item.substr(n + 1)).u8string();
    }
    FreeEnvironmentStringsW(raw);
#else
    for (char **p = environ; *p; ++p) {
      std::string item(*p);
      auto n = item.find('=');
      if (n != std::string::npos)
        vars[item.substr(0, n)] = item.substr(n + 1);
    }
#endif
    for (auto &[key, value] : extra)
      vars[key] = value;
    vars["GIT_TERMINAL_PROMPT"] = "0";
#if defined(_WIN32)
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    struct LaunchHandles {
      HANDLE ci = nullptr, co = nullptr, quiet = INVALID_HANDLE_VALUE;
      ~LaunchHandles() {
        if (ci) CloseHandle(ci);
        if (co) CloseHandle(co);
        if (quiet != INVALID_HANDLE_VALUE) CloseHandle(quiet);
      }
    } handles;
    auto &ci = handles.ci;
    auto &co = handles.co;
    auto &quiet = handles.quiet;
    require(CreatePipe(&ci, &input, &inherit, 65536) && CreatePipe(&output, &co, &inherit, 65536),
            "Cannot create child pipes");
    SetHandleInformation(input, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0);
    std::wstring line;
    for (auto &arg : args) {
      if (!line.empty())
        line += L' ';
      line += L'"';
      size_t slashes = 0;
      for (wchar_t ch : fs::u8path(arg).wstring()) {
        if (ch == L'\\') {
          ++slashes;
          continue;
        }
        line.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        line += ch;
        slashes = 0;
      }
      line.append(slashes * 2, L'\\');
      line += L'"';
    }
    std::wstring environment;
    for (auto &[key, value] : vars) {
      environment += fs::u8path(key + "=" + value).wstring();
      environment += L'\0';
    }
    environment += L'\0';
    quiet = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                               OPEN_EXISTING, 0, nullptr);
    require(quiet != INVALID_HANDLE_VALUE, "Cannot redirect child diagnostics");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = ci;
    startup.StartupInfo.hStdOutput = co;
    startup.StartupInfo.hStdError = quiet;
    PROCESS_INFORMATION pi{};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    require(InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes) != 0,
            "Cannot isolate child handles");
    HANDLE inherited[] = {ci, co, quiet};
    bool good = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          inherited, sizeof inherited, nullptr, nullptr) != 0;
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    good = good && job &&
           SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits) &&
           CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                          CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW |
                              EXTENDED_STARTUPINFO_PRESENT,
                          environment.data(), nullptr, &startup.StartupInfo, &pi);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    require(good, "Cannot start native child");
    process = pi.hProcess;
    const bool assigned = AssignProcessToJobObject(job, process) != 0;
    const bool resumed = assigned && ResumeThread(pi.hThread) != static_cast<DWORD>(-1);
    CloseHandle(pi.hThread);
    // A suspended process outside the job survives closing the job handle.
    if (!resumed) {
      TerminateProcess(process, 130);
      throw std::runtime_error(assigned ? "Cannot resume native child" : "Cannot assign child lifetime group");
    }

#else
    int in[2], out[2];
    require(::pipe(in) == 0, "Cannot create child input");
    if (::pipe(out) != 0) {
      ::close(in[0]);
      ::close(in[1]);
      throw std::runtime_error("Cannot create child output");
    }
    for (int fd : {in[0], in[1], out[0], out[1]})
      ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    std::vector<std::string> environment;
    for (auto &[key, value] : vars)
      environment.push_back(key + "=" + value);
    std::vector<char *> av, ev;
    for (auto &a : args)
      av.push_back(a.data());
    av.push_back(nullptr);
    for (auto &e : environment)
      ev.push_back(e.data());
    ev.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    for (int fd : {in[0], in[1], out[0], out[1]})
      posix_spawn_file_actions_addclose(&actions, fd);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    int result = posix_spawnp(&pid, args[0].c_str(), &actions, &attr, av.data(), ev.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(in[0]);
    ::close(out[1]);
    if (result) {
      ::close(in[1]);
      ::close(out[0]);
      throw std::runtime_error("Cannot start native child");
    }
    input = in[1];
    output = out[0];
    ::fcntl(output, F_SETFL, ::fcntl(output, F_GETFL, 0) | O_NONBLOCK);
#endif
  }
  bool running() {
    if (ended)
      return false;
#if defined(_WIN32)
    DWORD code = 0;
    GetExitCodeProcess(process, &code);
    if (code == STILL_ACTIVE)
      return true;
    status = static_cast<int>(code);
#else
    int result = 0;
    pid_t got;
    do {
      got = ::waitpid(pid, &result, WNOHANG);
    } while (got < 0 && errno == EINTR);
    if (got == 0)
      return true;
    if (got < 0) {
      status = 128;
    } else
      status = WIFEXITED(result) ? WEXITSTATUS(result) : 128 + WTERMSIG(result);
#endif
    ended = true;
    return false;
  }
  std::string receive() {
    char data[8192];
#if defined(_WIN32)
    DWORD available = 0, n = 0;
    if (!PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr) || !available)
      return {};
    if (!ReadFile(output, data, std::min<DWORD>(available, sizeof data), &n, nullptr))
      return {};
    return std::string(data, n);
#else
    ssize_t n;
    do {
      n = ::read(output, data, sizeof data);
    } while (n < 0 && errno == EINTR);
    return n > 0 ? std::string(data, static_cast<size_t>(n)) : "";
#endif
  }
  void send(const std::string &data) {
#if defined(_WIN32)
    DWORD n = 0;
    require(WriteFile(input, data.data(), static_cast<DWORD>(data.size()), &n, nullptr) && n == data.size(),
            "Agent input closed");
#else
    require(::write(input, data.data(), data.size()) == static_cast<ssize_t>(data.size()),
            "Agent input closed");
#endif
  }
  void terminate() {
#if defined(_WIN32)
    if (process) {
      if (!ended)
        TerminateJobObject(job, 130);
      WaitForSingleObject(process, 5000);
      CloseHandle(process);
      process = nullptr;
    }
    if (job) {
      CloseHandle(job);
      job = nullptr;
    }
    if (input) {
      CloseHandle(input);
      input = nullptr;
    }
    if (output) {
      CloseHandle(output);
      output = nullptr;
    }
#else
    if (pid > 0 && !ended) {
      ::kill(-pid, SIGKILL);
      int code = 0;
      while (::waitpid(pid, &code, 0) < 0 && errno == EINTR) {}
      ended = true;
      status = 130;
    }
    if (input >= 0) {
      ::close(input);
      input = -1;
    }
    if (output >= 0) {
      ::close(output);
      output = -1;
    }
#endif
  }
};
std::string command(std::vector<std::string> args, int timeout = 30,
                    const std::map<std::string, std::string> &env = {}) {
  Child child;
  child.start(std::move(args), env);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
  std::string out;
  while (true) {
    auto part = child.receive();
    out += part;
    require(out.size() <= 20 * 1024 * 1024, "Subprocess output too large");
    if (!child.running()) {
      while (!(part = child.receive()).empty())
        out += part;
      break;
    }
    require(std::chrono::steady_clock::now() < deadline, "Subprocess timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  require(child.status == 0, "Command failed; inspect workspace and configuration");
  return out;
}
