#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket invalid_socket = INVALID_SOCKET;
void close_socket(Socket fd) { closesocket(fd); }
#else
using Socket = int;
constexpr Socket invalid_socket = -1;
void close_socket(Socket fd) { ::close(fd); }
#endif
struct ScopedSocket {
  Socket fd;
  explicit ScopedSocket(Socket value) : fd(value) {}
  ScopedSocket(const ScopedSocket &) = delete;
  ScopedSocket &operator=(const ScopedSocket &) = delete;
  ~ScopedSocket() { if (fd != invalid_socket) close_socket(fd); }
};
static bool socket_readable(Socket fd, int milliseconds) {
#if defined(_WIN32)
  fd_set readers;
  FD_ZERO(&readers);
  FD_SET(fd, &readers);
  timeval tick{milliseconds / 1000, (milliseconds % 1000) * 1000};
  const int ready = ::select(0, &readers, nullptr, nullptr, &tick);
  if (ready == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) return false;
#else
  // A valid descriptor can exceed FD_SETSIZE in a long-lived process.
  pollfd reader{fd, POLLIN, 0};
  const int ready = ::poll(&reader, 1, milliseconds);
  if (ready < 0 && errno == EINTR) return false;
  require(!(reader.revents & POLLNVAL), "Invalid HTTP socket");
#endif
  require(ready >= 0, "Cannot wait for HTTP socket");
  return ready > 0;
}
struct Request {
  std::string method, path, body;
  std::map<std::string, std::string> headers;
};
std::string lower(std::string value) {
  for (char &c : value)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}
bool send_all(Socket fd, const std::string &value) {
  size_t offset = 0;
  while (offset < value.size()) {
    auto n = ::send(fd, value.data() + offset,
                    static_cast<int>(std::min<size_t>(value.size() - offset, 65536)), 0);
    if (n <= 0)
      return false;
    offset += static_cast<size_t>(n);
  }
  return true;
}
void reply(Socket fd, int code, const std::string &body,
           const std::string &mime = "application/json; charset=utf-8", const std::string &cookie = "") {
  auto header = "HTTP/1.1 " + std::to_string(code) + " Response\r\nContent-Type: " + mime +
                "\r\nContent-Length: " + std::to_string(body.size()) +
                "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: "
                "nosniff\r\nReferrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'self'; "
                "script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; "
                "frame-ancestors 'none'; base-uri 'none'; form-action 'self'\r\n";
  if (!cookie.empty())
    header += "Set-Cookie: " + cookie + "\r\n";
  send_all(fd, header + "\r\n" + body);
}
void response(Socket fd, int code, const J &data, const std::string &cookie = "") {
  reply(fd, code, json_dump(data), "application/json; charset=utf-8", cookie);
}
static std::atomic<bool> stopping_service{false};
Request request(Socket fd) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  auto bounded_receive = [&](char *bytes, size_t size) {
    for (;;) {
      require(!stopping_service, "Service is stopping");
      require(std::chrono::steady_clock::now() < deadline, "HTTP request deadline exceeded");
      if (socket_readable(fd, 100))
        break;
    }
    return ::recv(fd, bytes, static_cast<int>(size), 0);
  };
#if defined(_WIN32)
  DWORD timeout = 10000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char *>(&timeout), sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char *>(&timeout), sizeof timeout);
#else
  timeval timeout{10, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
#endif
  std::string data;
  char buffer[8192];
  size_t end;
  while ((end = data.find("\r\n\r\n")) == std::string::npos) {
    auto n = bounded_receive(buffer, sizeof buffer);
    require(n > 0, "Incomplete HTTP request");
    data.append(buffer, static_cast<size_t>(n));
    require(data.size() <= 65536, "HTTP headers too large");
  }
  Request result;
  std::istringstream in(data.substr(0, end));
  std::string version, line;
  in >> result.method >> result.path >> version;
  require(version == "HTTP/1.1" || version == "HTTP/1.0", "Invalid HTTP version");
  std::getline(in, line);
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    auto pos = line.find(':');
    require(pos != std::string::npos, "Invalid HTTP header");
    auto name = lower(line.substr(0, pos));
    require(!result.headers.count(name), "Duplicate HTTP header");
    result.headers[name] = trim(line.substr(pos + 1));
  }
  require(!result.headers.count("transfer-encoding"), "Transfer encoding unsupported");
  size_t length = 0;
  if (result.headers.count("content-length")) {
    auto value = result.headers["content-length"];
    require(!value.empty() && value.size() <= 8 &&
                std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c); }),
            "Invalid content length");
    length = static_cast<size_t>(std::stoul(value));
  }
  require(length <= 2 * 1024 * 1024, "HTTP body too large");
  result.body = data.substr(end + 4);
  while (result.body.size() < length) {
    auto n = bounded_receive(buffer, sizeof buffer);
    require(n > 0, "Incomplete HTTP body");
    result.body.append(buffer, static_cast<size_t>(n));
  }
  require(result.body.size() == length, "Unexpected bytes after HTTP body");
  auto query = result.path.find('?');
  if (query != std::string::npos)
    result.path.resize(query);
  return result;
}
