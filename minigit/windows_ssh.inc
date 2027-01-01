// Included inside Ssh::Session. Only validated ASCII URL components reach
// the command line. Use the system client directly, without a shell or PATH.
Handle process, input, output;

Session(const Destination &target, const std::string &service) {
  wchar_t system[MAX_PATH];
  const auto size = GetSystemDirectoryW(system, MAX_PATH);
  if (!size || size >= MAX_PATH) throw Error("Missing Windows system directory");
  const std::wstring exe = std::wstring(system) + L"\\OpenSSH\\ssh.exe";
  const std::string args =
      " -F NUL -T -oBatchMode=yes -oStrictHostKeyChecking=yes"
      " -oClearAllForwardings=yes -oConnectTimeout=20 -p " +
      target.port + " -- " + target.user_host + " " + service + " " + target.path;
  auto command = L"\"" + exe + L"\"" + std::wstring(args.begin(), args.end());
  SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  Handle child_in, child_out, errors, thread;
  errors.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE | FILE_SHARE_READ,
                             &security, OPEN_EXISTING, 0, nullptr);
  if (errors.value == INVALID_HANDLE_VALUE ||
      !CreatePipe(&child_in.value, &input.value, &security, 0) ||
      !CreatePipe(&output.value, &child_out.value, &security, 0) ||
      !SetHandleInformation(input.value, HANDLE_FLAG_INHERIT, 0) ||
      !SetHandleInformation(output.value, HANDLE_FLAG_INHERIT, 0))
    throw Error("Cannot create Windows SSH pipes");
  STARTUPINFOEXW extended{};
  auto &startup = extended.StartupInfo;
  startup.cb = sizeof(extended);
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  auto attributes = std::make_unique<unsigned char[]>(bytes);
  extended.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.get());
  if (!InitializeProcThreadAttributeList(extended.lpAttributeList, 1, 0, &bytes))
    throw Error("Cannot initialize SSH process attributes");
  struct Cleanup {
    LPPROC_THREAD_ATTRIBUTE_LIST list;
    ~Cleanup() { DeleteProcThreadAttributeList(list); }
  } cleanup{extended.lpAttributeList};
  HANDLE inherited[] = {child_in.value, child_out.value, errors.value};
  if (!UpdateProcThreadAttribute(extended.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                 inherited, sizeof(inherited), nullptr, nullptr))
    throw Error("Cannot restrict SSH handle inheritance");
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = child_in.value;
  startup.hStdOutput = child_out.value;
  startup.hStdError = errors.value;
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                      CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup, &info))
    throw Error("Cannot start Windows OpenSSH client");
  process.value = info.hProcess;
  thread.value = info.hThread;
}

void stop() {
  if (WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT)
    TerminateProcess(process.value, 1);
}
~Session() { stop(); }

bool receive_windows(std::string &out, std::size_t limit) {
  for (;;) {
    if (Clock::now() >= deadline) throw Error("Git SSH transfer timed out");
    DWORD available = 0;
    if (!PeekNamedPipe(output.value, nullptr, 0, nullptr, &available, nullptr)) {
      if (GetLastError() == ERROR_BROKEN_PIPE) return false;
      throw Error("Git SSH pipe failed");
    }
    if (!available) {
      Sleep(5);
      continue;
    }
    char buf[16384];
    DWORD count = 0;
    if (!ReadFile(output.value, buf, std::min<DWORD>(available, sizeof buf), &count, nullptr))
      throw Error("Git SSH read failed");
    if (count > limit - out.size()) throw Error("Git SSH output exceeds its limit");
    out.append(buf, count);
    return true;
  }
}

bool read_advertisement(std::string &result) {
  return receive_windows(result, advertisement_limit);
}

void exchange_windows(std::string_view body, std::string &out) {
  // Drain stdout concurrently so a full pipe cannot block a large push.
  bool written = false;
  std::thread writer([&, body]() mutable {
    while (!body.empty()) {
      DWORD count = 0;
      if (!WriteFile(input.value, body.data(), static_cast<DWORD>(body.size()), &count, nullptr) || !count)
        break;
      body.remove_prefix(count);
    }
    written = body.empty();
    input.close();
  });
  try {
    while (receive_windows(out, transfer_limit)) {}
    while (WaitForSingleObject(process.value, 10) != WAIT_OBJECT_0)
      if (Clock::now() >= deadline) throw Error("Git SSH transfer timed out");
  } catch (...) {
    stop();
    writer.join();
    throw;
  }
  writer.join();
  DWORD status = 0;
  if (!written || !GetExitCodeProcess(process.value, &status) || status)
    throw Error("Git SSH service failed");
  completed = true;
}
