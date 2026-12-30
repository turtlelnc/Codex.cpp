// C++17 local/hosted web runtime. UI and Agent JSON protocol are shared.
#include <mutex>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <csignal>
#include <cwctype>
#include <regex>
#include <git2.h>
#include "codex_resources.h"
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Bcrypt.lib")
#else
#include <dirent.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <spawn.h>
#include <sys/file.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
extern char **environ;
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif
namespace native_web {
using J = Json;
void require(bool condition,const std::string& message);
bool ipv4_address(const std::string& address) {
  std::istringstream input(address);std::string octet;int count=0;
  while(std::getline(input,octet,'.')){
    if(octet.empty()||octet.size()>3||(octet.size()>1&&octet.front()=='0')||
      !std::all_of(octet.begin(),octet.end(),[](unsigned char c){return std::isdigit(c);})||std::stoi(octet)>255)return false;
    ++count;
  }
  return count==4&&!address.empty()&&address.back()!='.';
}
J obj(std::initializer_list<std::pair<const std::string, J>> fields = {}) {
  J j;
  j.kind = J::Object;
  j.fields = fields;
  return j;
}
J arr(std::vector<J> items = {}) {
  J j;
  j.kind = J::Array;
  j.items = std::move(items);
  return j;
}
J str(std::string s) {
  J j;
  j.kind = J::String;
  j.value = std::move(s);
  return j;
}
J boolean(bool b) {
  J j;
  j.kind = J::Other;
  j.value = b ? "true" : "false";
  return j;
}
J number(long long n) {
  J j;
  j.kind = J::Other;
  j.value = std::to_string(n);
  return j;
}
std::string text(const J &j, const std::string &k, std::string fallback = "") {
  auto p = j.get(k);
  return p && p->kind == J::String ? p->value : fallback;
}
bool flag(const J &j, const std::string &k) {
  auto p = j.get(k);
  return p && p->kind == J::Other && p->value == "true";
}
J field(const J &j, const std::string &k, J fallback = J{}) {
  auto p = j.get(k);
  return p ? *p : fallback;
}
#include "src/git/git.inc"
void require(bool good, const std::string &why) {
  if (!good)
    throw std::runtime_error(why);
}
#include "src/git/git_server.inc"
std::string entropy() {
  unsigned char bytes[32];
#if defined(_WIN32)
  require(BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0,
          "Random generator unavailable");
#else
  int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  require(fd >= 0, "Random generator unavailable");
  size_t count = 0;
  while (count < sizeof bytes) {
    auto n = ::read(fd, bytes + count, sizeof bytes - count);
    if (n <= 0) {
      ::close(fd);
      throw std::runtime_error("Random generator failed");
    }
    count += static_cast<size_t>(n);
  }
  ::close(fd);
#endif
  std::string out;
  for (auto b : bytes) {
    out += "0123456789abcdef"[b >> 4];
    out += "0123456789abcdef"[b & 15];
  }
  return out;
}
bool same(const std::string &a, const std::string &b) {
  unsigned difference = static_cast<unsigned>(a.size() ^ b.size());
  for (size_t i = 0; i < a.size(); ++i)
    difference |= static_cast<unsigned char>(a[i]) ^ (i < b.size() ? static_cast<unsigned char>(b[i]) : 0u);
  return difference == 0;
}
// SHA-256 is used for optimistic editor versions and credential fingerprints.
std::string digest(std::string data) {
  static constexpr uint32_t k[] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
      0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
      0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
      0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
      0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
      0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
  uint32_t h[] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
  data += '\x80';
  while (data.size() % 64 != 56)
    data += '\0';
  for (int i = 7; i >= 0; --i)
    data += static_cast<char>(bits >> (i * 8));
  auto rr = [](uint32_t v, int n) { return (v >> n) | (v << (32 - n)); };
  for (size_t off = 0; off < data.size(); off += 64) {
    uint32_t w[64]{};
    for (int i = 0; i < 16; ++i)
      for (int j = 0; j < 4; ++j)
        w[i] = (w[i] << 8) | static_cast<unsigned char>(data[off + static_cast<size_t>(4 * i + j)]);
    for (int i = 16; i < 64; ++i)
      w[i] = w[i - 16] + (rr(w[i - 15], 7) ^ rr(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
             (rr(w[i - 2], 17) ^ rr(w[i - 2], 19) ^ (w[i - 2] >> 10));
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], v = h[7];
    for (int i = 0; i < 64; ++i) {
      uint32_t t = v + (rr(e, 6) ^ rr(e, 11) ^ rr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i],
               u = (rr(a, 2) ^ rr(a, 13) ^ rr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      v = g;
      g = f;
      f = e;
      e = d + t;
      d = c;
      c = b;
      b = a;
      a = t + u;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += v;
  }
  std::ostringstream out;
  for (auto v : h)
    out << std::hex << std::setw(8) << std::setfill('0') << v;
  return out.str();
}
bool identifier(const std::string &s) {
  return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '-';
  });
}
#include "src/team/team_protocol.inc"
static bool valid_reasoning_effort(const std::string& value) {
  return std::set<std::string>{"", "none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra"}.count(value) != 0;
}
bool model_name(const std::string &s) {
  return s.size() <= 200 && std::all_of(s.begin(), s.end(), [](unsigned char c) {
           return std::isalnum(c) || std::string("._:/-").find(static_cast<char>(c)) != std::string::npos;
         });
}
bool valid_utf8(const std::string &data) {
  for (size_t i = 0; i < data.size();) {
    unsigned char a = static_cast<unsigned char>(data[i]);
    size_t n = a < 128                  ? 1
               : a >= 0xc2 && a <= 0xdf ? 2
               : a >= 0xe0 && a <= 0xef ? 3
               : a >= 0xf0 && a <= 0xf4 ? 4
                                        : 0;
    if (!n || i + n > data.size())
      return false;
    for (size_t j = 1; j < n; ++j) {
      auto c = static_cast<unsigned char>(data[i + j]);
      if (c < 0x80 || c > 0xbf)
        return false;
    }
    if (n >= 3) {
      auto c = static_cast<unsigned char>(data[i + 1]);
      if ((a == 0xe0 && c < 0xa0) || (a == 0xed && c >= 0xa0) || (a == 0xf0 && c < 0x90) ||
          (a == 0xf4 && c >= 0x90))
        return false;
    }
    i += n;
  }
  return true;
}

// Preserve a complete UTF-8 prefix when bounding model-visible context by bytes.
std::string utf8_prefix(const std::string& text,size_t limit){
  size_t end=std::min(limit,text.size());
  while(end&&end<text.size()&&(static_cast<unsigned char>(text[end])&0xc0)==0x80)--end;
  return text.substr(0,end);
}

void protect(const fs::path &path) {
#if defined(_WIN32)
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  require(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)",
                                                               SDDL_REVISION_1, &descriptor, nullptr) != 0,
          "Cannot create private ACL");
  bool good = SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                               descriptor) != 0;
  LocalFree(descriptor);
  require(good, "Cannot protect private state");
#else
  (void)path;
#endif
}
void private_dir(const fs::path &path) {
  std::error_code ec;
  fs::create_directories(path, ec);
  require(!ec && !fs::is_symlink(path) && fs::is_directory(path), "Unsafe service directory");
  protect(path);
#if !defined(_WIN32)
  struct stat info{};
  require(::lstat(path.c_str(), &info) == 0 && info.st_uid == getuid(),
          "Service directory must belong to current user");
  require(::chmod(path.c_str(), 0700) == 0, "Cannot protect service directory");
#endif
}
std::string read_bytes(const fs::path &path, size_t limit = 16 * 1024 * 1024) {
#if defined(_WIN32)
  HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  require(handle != INVALID_HANDLE_VALUE, "Cannot read file");
  BY_HANDLE_FILE_INFORMATION info{};
  bool good = GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandle(handle, &info) &&
              !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
              info.nNumberOfLinks == 1 && info.nFileSizeHigh == 0 && info.nFileSizeLow <= limit;
  if (!good) {
    CloseHandle(handle);
    throw std::runtime_error("Missing, linked or oversized file");
  }
  std::string output(info.nFileSizeLow, '\0');
  DWORD n = 0;
  good =
      ReadFile(handle, output.data(), static_cast<DWORD>(output.size()), &n, nullptr) && n == output.size();
  CloseHandle(handle);
  require(good, "Cannot read file");
  return output;
#else
  int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  require(fd >= 0, "Cannot read file");
  struct stat info{};
  if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size < 0 ||
      static_cast<uint64_t>(info.st_size) > limit) {
    ::close(fd);
    throw std::runtime_error("Missing, linked or oversized file");
  }
  std::string out;
  char buffer[8192];
  while (true) {
    auto n = ::read(fd, buffer, sizeof buffer);
    if (!n)
      break;
    if (n < 0) {
      ::close(fd);
      throw std::runtime_error("Cannot read file");
    }
    out.append(buffer, static_cast<size_t>(n));
    if (out.size() > limit) {
      ::close(fd);
      throw std::runtime_error("File exceeds limit");
    }
  }
  ::close(fd);
  return out;
#endif
}

J read_json(const fs::path &path, size_t limit = 16 * 1024 * 1024) {
  if (!fs::exists(path))
    return obj();
  auto parsed = parse_json(read_bytes(path, limit));
  require(parsed && parsed->kind == J::Object, "Invalid saved state");
  return *parsed;
}
void atomic_save(const fs::path &path, const J &value, size_t limit = std::string::npos) {
  auto temporary = path;
  temporary += "." + entropy();
  auto data = json_dump(value);
  require(data.size() <= limit, "Saved state exceeds size limit");
#if defined(_WIN32)
  struct RemovePartial {fs::path path;~RemovePartial(){std::error_code ignored;fs::remove(path,ignored);}} remove_partial{temporary};
  std::ofstream stream(temporary, std::ios::binary);
  stream << data;
  stream.flush();
  require(bool(stream),"Cannot write state file");
  stream.close();
  require(bool(stream),"Cannot close state file");
  protect(temporary);
  require(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
              0,
          "Cannot save state");
#else
  int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  require(fd >= 0, "Cannot create state file");
  size_t offset = 0;
  while (offset < data.size()) {
    auto n = ::write(fd, data.data() + offset, data.size() - offset);
    if (n <= 0) {
      ::close(fd);
      fs::remove(temporary);
      throw std::runtime_error("Cannot save state");
    }
    offset += static_cast<size_t>(n);
  }
  if(::fsync(fd)!=0){::close(fd);fs::remove(temporary);throw std::runtime_error("Cannot sync state file");}
  ::close(fd);
  if (::rename(temporary.c_str(), path.c_str()) != 0) {
    ::unlink(temporary.c_str());
    throw std::runtime_error("Cannot replace state");
  }
  int directory = ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  require(directory >= 0, "Cannot sync state directory");
  int synced = ::fsync(directory);
  ::close(directory);
  require(synced == 0, "Cannot sync state directory");
#endif
}
#include "src/web/settings_store.inc"
#include "src/web/workspace.inc"
#include "src/web/child.inc"
#include "src/web/app.inc"
#include "src/web/http.inc"
#include "src/web/service.inc"
fs::path executable(const char *argv0) {
  std::error_code ec;
#if defined(_WIN32)
  std::vector<wchar_t> path(32768);
  auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  require(size && size < path.size(), "Cannot locate executable");
  return fs::path(std::wstring(path.data(), size));
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> path(size);
  require(_NSGetExecutablePath(path.data(), &size) == 0, "Cannot locate executable");
  return fs::canonical(path.data());
#else
  auto path = fs::read_symlink("/proc/self/exe", ec);
  if (!ec)
    return path;
  return fs::canonical(argv0);
#endif
}
#include "src/git/agent_git.inc"
#include "src/web/web_multi.inc"
#include "src/web/web_team.inc"
void child_mode(int &argc, char **&argv, std::vector<char *> &storage) {
#if defined(__linux__)
  if (argc > 2 && std::string(argv[1]) == "--native-child") {
    pid_t parent = static_cast<pid_t>(std::stol(argv[2]));
    require(parent > 1 && ::prctl(PR_SET_PDEATHSIG, SIGKILL) == 0 && ::getppid() == parent,
            "Native parent is gone");
    storage.push_back(argv[0]);
    for (int i = 3; i < argc; ++i)
      storage.push_back(argv[i]);
    argc = static_cast<int>(storage.size());
    storage.push_back(nullptr);
    argv = storage.data();
  }
#else
  (void)argc;
  (void)argv;
  (void)storage;
#endif
}
int main(int argc, char **argv) {
  try {
    std::vector<char*> plugin_argument_storage;
#if defined(_WIN32)
    int wide_count = 0;
    auto wide_args = CommandLineToArgvW(GetCommandLineW(), &wide_count);
    require(wide_args != nullptr, "Cannot read Windows command line");
    std::vector<std::string> utf8_arguments;
    for (int i = 0; i < wide_count; ++i)
      utf8_arguments.push_back(fs::path(wide_args[i]).u8string());
    LocalFree(wide_args);
    std::vector<char *> native_pointers;
    for (auto &value : utf8_arguments)
      native_pointers.push_back(value.data());
    native_pointers.push_back(nullptr);
    argc = wide_count;
    argv = native_pointers.data();
#endif
    std::vector<char*> portable_argument_storage;portable_arguments(argc,argv,portable_argument_storage);
    plugin_arguments(argc, argv, plugin_argument_storage);
    std::string override_root;
    std::string operation = argc > 1 ? argv[1] : "web", host, origin, add_user, revoke_user;
    require(operation!="serve"||portable_config.root.empty(),"Portable profiles are local-only; hosted services require their own state-dir");
    int port = 8765;
    auto self = executable(argv[0]);
    fs::path home = own_auth_path().parent_path(), state, assets;
    std::vector<std::string> arguments = {argv[0]};
    bool explicit_options = false;
    for (int i = 2; i < argc; ++i) {
      std::string arg = argv[i];
      if (arg == "--help" || arg == "-h") {
        std::cout << "Native web: codex-cpp web [--root DIR] [--port 8765] [provider options]\nHosted web: "
                     "codex-cpp serve --state-dir DIR [--host 0.0.0.0] [--port 8765] [--origin URL]\nAccounts: "
                     "codex-cpp serve --state-dir DIR --add-user USER\nNo Python runtime required. WebUI "
                     "is embedded; --web-dir DIR overrides it.\n";
        return 0;
      }
      if (arg == "--port" || arg == "--host" || arg == "--origin" || arg == "--state-dir" ||
          arg == "--web-dir" || arg == "--add-user" || arg == "--revoke-user") {
        require(i + 1 < argc, "Missing option value");
        std::string value = argv[++i];
        if (arg == "--port")
          port = std::stoi(value);
        else if (arg == "--host")
          host = value;
        else if (arg == "--origin")
          origin = value;
        else if (arg == "--state-dir")
          state = fs::absolute(fs::u8path(value));
        else if (arg == "--web-dir")
          assets = fs::absolute(fs::u8path(value));
        else if (arg == "--add-user")
          add_user = value;
        else
          revoke_user = value;
        continue;
      }
      require(std::set<std::string>{"--root", "--provider", "--model", "--base-url", "--api", "--api-key-env",
                                    "--no-api-key", "--reasoning"}
                  .count(arg) || AgentBudget::option(arg),
              "Unsupported web option; execution policy is chosen in the page");
      if (arg != "--root")
        explicit_options = true;
      arguments.push_back(arg);
      if (arg != "--no-api-key") {
        require(i + 1 < argc, "Missing option value");
        if (arg == "--root")
          override_root = argv[i + 1];
        arguments.push_back(argv[++i]);
      }
    }
    std::vector<char *> pointers;
    for (auto &arg : arguments)
      pointers.push_back(arg.data());
    std::string why;
    auto parsed = parse_options(static_cast<int>(pointers.size()), pointers.data(), why);
    require(parsed.has_value(), why);
    require(parsed->prompt.empty(), "Web service takes provider options, not a prompt");
    auto opt = *parsed;
    if (!override_root.empty())
      opt.root = fs::u8path(override_root);
    opt.root = fs::canonical(opt.root);
#if !defined(_WIN32)
    require(getuid() != 0, "Run as an ordinary account, never root");
    ::signal(SIGPIPE, SIG_IGN);
#endif
    require(port >= 1 && port <= 65535, "Port must be 1..65535");
    if(host.empty())host=operation=="serve"&&origin.empty()?"0.0.0.0":"127.0.0.1";
    require(ipv4_address(host),"Use a numeric IPv4 listen address");
    std::unique_ptr<Service> service;
    if (operation == "serve") {
      require(!explicit_options, "Configure hosted providers per project or personal context in the page");
      require(!state.empty(), "Hosted mode requires --state-dir");
      auto hosted = std::make_unique<HostedService>(state, opt);
      if (!add_user.empty()) {
        std::cout << "Account: " << add_user
                  << "\nLogin token (save privately): " << hosted->add_user(add_user) << '\n';
        return 0;
      }
      if (!revoke_user.empty()) {
        require(hosted->database.fields["users"].fields.erase(revoke_user) > 0, "Account not found");
        hosted->persist();
        std::cout << "Account revoked\n";
        return 0;
      }
      hosted->direct_access=origin.empty();
      service = std::move(hosted);
    } else {
      require(host == "127.0.0.1", "Local mode only binds loopback");
      service = std::make_unique<LocalService>();
      service->home = home;
      service->local = std::make_unique<App>(opt.root, self, home, opt, explicit_options);
    }
    execution.initialize(opt.root);
    service->binary = self;
    service->web = assets;
    service->host = host;
    service->port = port;
    if (origin.empty())origin = "http://"+(host=="0.0.0.0"?std::string("127.0.0.1"):host)+":"+std::to_string(port);
    origin=browser_origin(origin);
    auto start = origin.find("://");
    require(start != std::string::npos, "Invalid browser origin");
    service->authority = origin.substr(start + 3);
    require(!service->authority.empty() &&
                service->authority.find_first_of("/@?#\r\n\t ") == std::string::npos,
            "Use an origin without path or credentials");
    service->origin = origin;
    require(assets.empty() || (fs::is_regular_file(assets / "index.html") && fs::is_regular_file(assets / "app.js") &&
                fs::is_regular_file(assets / "style.css")), "Incomplete --web-dir assets");
    service->listen();
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "Web service: " << e.what() << '\n';
    return 2;
  }
}
} // namespace native_web

static ToolResult run_libgit_tool(const std::string &tool,const std::string &arguments,const fs::path &root,bool write,SandboxMode mode,const std::function<void()> &tick,bool watch){return native_web::run_agent_tool(tool,arguments,root,write,mode,tick,watch);}
