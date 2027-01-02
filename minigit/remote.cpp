#include "remote.h"
#include "digest.h"
#include "shallow.h"
#ifdef MINIGIT_SSH
#include "ssh.h"
#endif
#include "metadata_io.h"
#include "transfer_pack.h"
#include "write.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <curl/curl.h>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

namespace minigit {
namespace {
namespace fs = std::filesystem;
using metadata_io::Directory;
using metadata_io::Lock;
constexpr size_t max_response = 256U * 1024 * 1024;

struct Buffer {
  size_t limit;
  std::string bytes;
  static size_t append(char *ptr, size_t size, size_t count,
                       void *context) noexcept {
    auto &out = *static_cast<Buffer *>(context);
    if (!size || count > (out.limit - out.bytes.size()) / size)
      return 0;
    try {
      out.bytes.append(ptr, size * count);
    } catch (...) {
      return 0;
    }
    return size * count;
  }
};

struct Http {
  std::string url, service;
  bool auth;
  Http(std::string address, bool push, bool authenticate)
      : url(std::move(address)),
        service(push ? "git-receive-pack" : "git-upload-pack"),
        auth(authenticate) {
    if (url.size() > 8192 || url.find_first_of("@?#\\\"") != url.npos ||
        std::any_of(url.begin(), url.end(),
                    [](unsigned char c) { return c <= 32 || c == 127; }))
      throw Error(
          "Expected a repository URL without credentials, query or fragment");
    const std::string local = "http://127.0.0.1:";
    if (url.compare(0, 8, "https://") != 0) {
      const auto end = url.find('/', local.size());
      if (auth || url.compare(0, local.size(), local) != 0 || end == url.npos ||
          end == local.size() ||
          url.find_first_not_of("0123456789", local.size()) != end)
        throw Error("HTTPS required except for unauthenticated IPv4 loopback");
    }
    while (!url.empty() && url.back() == '/')
      url.pop_back();
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
      throw Error("Cannot initialize HTTP");
  }
  ~Http() { curl_global_cleanup(); }
  Http(const Http &) = delete;

  std::string request(const std::string *body = nullptr) const {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(
        curl_easy_init(), curl_easy_cleanup);
    if (!handle)
      throw Error("Cannot open HTTP client");
    auto *c = handle.get();
    auto set = [&](CURLoption opt, auto value) {
      if (curl_easy_setopt(c, opt, value) != CURLE_OK)
        throw Error("Cannot configure HTTP request");
    };
    const auto endpoint =
        url + (body ? "/" + service : "/info/refs?service=" + service);
    const auto mime =
        "application/x-" + service + (body ? "-result" : "-advertisement");
    Buffer response{body ? max_response : 16 * 1024 * 1024, {}};
    set(CURLOPT_URL, endpoint.c_str());
    set(CURLOPT_USERAGENT, "git/MiniGit-1.0");
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_CONNECTTIMEOUT, 15L);
    set(CURLOPT_TIMEOUT, 180L);
    set(CURLOPT_FOLLOWLOCATION, 0L);
    set(CURLOPT_WRITEFUNCTION, Buffer::append);
    set(CURLOPT_WRITEDATA, &response);
    if (url.compare(0, 7, "http://") == 0)
      set(CURLOPT_NOPROXY, "*");
    if (auth) {
      auto user = std::getenv("MINIGIT_HTTP_USER"),
           token = std::getenv("MINIGIT_HTTP_TOKEN");
      if (!user || !*user || !token || !*token)
        throw Error("Missing MiniGit HTTP credentials");
      set(CURLOPT_USERNAME, user);
      set(CURLOPT_PASSWORD, token);
      set(CURLOPT_HTTPAUTH, static_cast<long>(CURLAUTH_BASIC));
    }
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        nullptr, curl_slist_free_all);
    auto header = [&](const std::string &line) {
      auto *next = curl_slist_append(headers.get(), line.c_str());
      if (!next)
        throw Error("Cannot create HTTP headers");
      headers.release();
      headers.reset(next);
    };
    header("Accept: " + mime);
    if (body) {
      header("Content-Type: application/x-" + service + "-request");
      header("Expect:");
      set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body->size()));
      set(CURLOPT_POSTFIELDS, body->data());
    }
    set(CURLOPT_HTTPHEADER, headers.get());
    auto result = curl_easy_perform(c);
    // A receive-pack POST can already have updated the remote.
    if ((!body || service == "git-upload-pack") &&
        (result == CURLE_PARTIAL_FILE || result == CURLE_GOT_NOTHING ||
         result == CURLE_RECV_ERROR)) {
      response.bytes.clear();
      result = curl_easy_perform(c);
    }
    if (result != CURLE_OK)
      throw Error(std::string("Git HTTP transfer failed: ") +
                  curl_easy_strerror(result));
    long code = 0;
    char *type = nullptr;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(c, CURLINFO_CONTENT_TYPE, &type);
    if (code != 200)
      throw Error("Git HTTP status " + std::to_string(code));
    if (!type || std::string_view(type).substr(
                     0, std::string_view(type).find(';')) != mime)
      throw Error("Expected Git smart HTTP response");
    return std::move(response.bytes);
  }
};

struct Transport {
  std::string url, service;
  std::unique_ptr<Http> http;
#ifdef MINIGIT_SSH
  std::unique_ptr<Ssh> ssh;
#endif
  Transport(std::string address, bool push, bool auth) {
#ifdef MINIGIT_SSH
    if (address.rfind("ssh://", 0) == 0) {
      if (auth || address.find_first_of("\"\\\r\n") != address.npos)
        throw Error("Invalid SSH URL or authentication option");
      ssh = std::make_unique<Ssh>(address, push);
      service = ssh->service;
      url = address;
      return;
    }
#endif
    http = std::make_unique<Http>(address, push, auth);
    service = http->service;
    url = http->url;
  }
  std::string request(const std::string *body = nullptr) const {
#ifdef MINIGIT_SSH
    if (ssh)
      return ssh->request(body);
#endif
    return http->request(body);
  }
  std::string marker(const std::string &ref) const {
    std::string result = "\t\tMiniGit ";
    constexpr char digits[] = "0123456789abcdef";
    for (unsigned char byte : object_storage::digest(url + '\0' + ref, 32)) {
      result += digits[byte >> 4];
      result += digits[byte & 15];
    }
    return result + "\n";
  }
};
std::string packet(const std::string &line) {
  if (line.size() > 65516)
    throw Error("Git packet too large");
  char header[5];
  std::snprintf(header, sizeof(header), "%04x",
                static_cast<unsigned>(line.size() + 4));
  return header + line;
}

std::optional<std::string_view> next_packet(std::string_view &data) {
  if (data.size() < 4)
    throw Error("Truncated Git packet length");
  unsigned length = 0;
  auto result = std::from_chars(data.data(), data.data() + 4, length, 16);
  if (result.ec != std::errc{} || result.ptr != data.data() + 4 ||
      length > 65520 || length > data.size())
    throw Error("Invalid Git packet length");
  data.remove_prefix(4);
  if (!length)
    return {};
  if (length < 4)
    throw Error("Unsupported Git packet");
  auto line = data.substr(0, length - 4);
  data.remove_prefix(length - 4);
  if (!line.empty() && line.back() == '\n')
    line.remove_suffix(1);
  if (line.substr(0, 4) == "ERR ")
    throw Error("Remote Git service refused request");
  return line;
}

struct Advertisement {
  std::map<std::string, std::string> refs;
  std::set<std::string> caps;
  std::string branch, format = "sha1";
  size_t width() const { return format == "sha1" ? 40 : 64; }
  explicit Advertisement(const Transport &http) {
    auto response = http.request();
    std::string_view data(response);
    if (next_packet(data) != "# service=" + http.service || next_packet(data))
      throw Error("Invalid Git service header");
    bool first = true;
    while (auto line = next_packet(data)) {
      auto nul = line->find('\0');
      if (nul != line->npos) {
        if (!first)
          throw Error("Unexpected Git capabilities");
        std::istringstream tokens(std::string(line->substr(nul + 1)));
        std::string token;
        while (tokens >> token) {
          caps.insert(token);
          if (token.find("object-format=") == 0)
            format = token.substr(14);
          const std::string prefix = "symref=HEAD:refs/heads/";
          if (token.find(prefix) == 0)
            branch = token.substr(prefix.size());
        }
        *line = line->substr(0, nul);
      }
      first = false;
      auto separator = line->find(' ');
      auto id = line->substr(0, separator);
      if ((format != "sha1" && format != "sha256") || separator != width() ||
          id.find_first_not_of("0123456789abcdef") != id.npos ||
          refs.size() >= 100000)
        throw Error("Invalid Git advertisement");
      auto ref = line->substr(separator + 1);
      if (ref.empty() || !refs.emplace(ref, id).second)
        throw Error("Invalid advertised reference");
    }
    if (!data.empty())
      throw Error("Trailing Git advertisement data");
    if (branch.empty() && refs.count("HEAD")) {
      for (const auto &[name, id] : refs)
        if (name.find("refs/heads/") == 0 && id == refs.at("HEAD")) {
          branch = name.substr(11);
          break;
        }
    }
  }
  std::string format_cap() const {
    return caps.count("object-format=" + format) ? " object-format=" + format
                                                 : "";
  }
};

void check_branch(const std::string &branch) {
  if (branch.empty() || branch.size() > 1024 || branch.front() == '-' ||
      branch == "HEAD" || branch.find_first_of("~^:?*[\\\"") != branch.npos ||
      branch.find("..") != branch.npos || branch.find("@{") != branch.npos ||
      branch.back() == '.' ||
      std::any_of(branch.begin(), branch.end(),
                  [](unsigned char c) { return c <= 32 || c == 127; }))
    throw Error("Invalid remote branch");
  for (size_t start = 0;;) {
    auto slash = branch.find('/', start);
    auto part = branch.substr(start, slash - start);
    if (part.empty() || part.front() == '.' ||
        (part.size() >= 5 && part.substr(part.size() - 5) == ".lock"))
      throw Error("Invalid remote branch component");
    if (slash == branch.npos)
      break;
    start = slash + 1;
  }
}

std::string download(const Transport &http, const Advertisement &ad,
                     const std::string &ref, std::set<std::string> &boundary,
                     unsigned depth, const std::string &have = {}) {
  if (!ad.refs.count(ref))
    throw Error("Branch missing on remote");
  const auto &id = ad.refs.at(ref);
  auto capabilities = ad.format_cap();
  if (ad.caps.count("ofs-delta"))
    capabilities += " ofs-delta";
  auto request = packet("want " + id + capabilities + "\n");
  if ((depth || !boundary.empty()) && !ad.caps.count("shallow"))
    throw Error("Remote lacks shallow support");
  for (const auto &cut : boundary)
    request += packet("shallow " + cut + "\n");
  if (depth)
    request += packet("deepen " + std::to_string(depth) + "\n");
  request += "0000";
  if (!have.empty())
    request += packet("have " + have + "\n");
  request += packet("done\n");
  auto response = http.request(&request);
  std::string_view bytes(response);
  if (depth) {
    while (auto line = next_packet(bytes)) {
      if (line->substr(0, 8) != "shallow " || line->size() != 8 + ad.width() ||
          line->find_first_not_of("0123456789abcdef", 8) != line->npos ||
          boundary.size() >= 100000 ||
          !boundary.emplace(line->substr(8)).second)
        throw Error("Invalid remote shallow boundary");
    }
  }
  auto ack = next_packet(bytes);
  if ((ack != "NAK" && (have.empty() || ack != "ACK " + have)) ||
      bytes.substr(0, 4) != "PACK")
    throw Error("Expected non-thin Git pack");
  response.erase(0, response.size() - bytes.size());
  return response;
}

void push(const Repository &repo, const Transport &http,
          const Advertisement &ad, const std::string &ref) {
  auto local = repo.read_ref(ref);
  if (!local || local->kind != Reference::Kind::direct ||
      !ad.caps.count("report-status"))
    throw Error("Push needs a direct local branch and remote report-status");
  auto old = ad.refs.count(ref) ? ad.refs.at(ref) : std::string{};
  if (old == local->value)
    return;
  if (!validate_history(repo, local->value, old))
    throw Error("Non-fast-forward push refused");
  auto command = (old.empty() ? std::string(ad.width(), '0') : old) + " " +
                 local->value + " " + ref;
  auto request =
      packet(command + '\0' + "report-status" + ad.format_cap() + "\n") +
      "0000";
  request += export_pack(repo, local->value, old);
  auto response = http.request(&request);
  std::string_view data(response);
  if (next_packet(data) != "unpack ok" || next_packet(data) != "ok " + ref ||
      next_packet(data) || !data.empty())
    throw Error(
        "Push rejected or incomplete; verify remote branch before retrying");
}

void receive(const Repository &repo, const std::string &tip,
             const std::string &pack, const std::string &marker,
             const std::set<std::string> &boundary, bool initial = false,
             bool unshallow = false) {
  Directory git(repo.git_dir());
  Lock fetch(git, "FETCH_HEAD");
  Lock shallow(git, "shallow");
  if (!initial && read_shallow(repo) != boundary)
    throw Error("Shallow state changed during fetch");
  import_pack(repo, pack);
  if (unshallow) {
    validate_history(repo, tip, {}, boundary, HistoryMode::restore);
    fs::remove(repo.git_dir() / "shallow");
  } else {
    validate_history(repo, tip, {}, boundary,
                     initial ? HistoryMode::shallow_clone
                             : HistoryMode::normal);
    if (initial && !boundary.empty()) {
      std::string lines;
      for (const auto &cut : boundary)
        lines += cut + "\n";
      shallow.publish(lines, false);
    }
  }
  fetch.publish(tip + marker);
}

void clone(const fs::path &dest, const Transport &http, const Advertisement &ad,
           const std::string &branch, unsigned depth) {
  if (fs::exists(fs::symlink_status(dest)))
    throw Error("Clone destination must not exist");
  const auto ref = "refs/heads/" + branch;
  std::set<std::string> boundary;
  auto pack = download(http, ad, ref, boundary, depth);
  // Prepare everything beside the destination. Only a complete checkout becomes
  // visible.
  auto staging = dest;
  staging += ".minigit-clone";
  if (!fs::create_directory(staging))
    throw Error("Clone staging directory already exists");
  try {
    initialize(staging, ad.format);
    auto repo = Repository::open(staging);
    receive(repo, ad.refs.at(ref), pack, http.marker(ref), boundary, true);
    {
      Directory git(repo.git_dir());
      Lock(git, "HEAD").publish("ref: " + ref + "\n");
      auto parent = std::make_unique<Directory>(repo.git_dir());
      std::string tracking = "refs/remotes/origin/" + branch;
      for (size_t pos = tracking.find('/'); pos != tracking.npos;
           pos = tracking.find('/')) {
        parent =
            std::make_unique<Directory>(*parent, tracking.substr(0, pos), true);
        tracking.erase(0, pos + 1);
      }
      Lock(*parent, tracking).publish(ad.refs.at(ref) + "\n", false);
    }
    reset(repo, ad.refs.at(ref), true);
    std::ofstream config(repo.git_dir() / "config",
                         std::ios::app | std::ios::binary);
    config << "[remote \"origin\"]\n url = \"" << http.url << "\"\n fetch = \"+"
           << ref << ":refs/remotes/origin/" << branch << "\"\n"
           << "[branch \"" << branch << "\"]\n remote = origin\n merge = \""
           << ref << "\"\n";
    config.close();
    if (!config)
      throw Error("Cannot write clone configuration");
    if (fs::exists(fs::symlink_status(dest)))
      throw Error("Clone destination appeared");
    fs::rename(staging, dest);
  } catch (...) {
    std::error_code ec;
    fs::remove_all(staging, ec);
    throw;
  }
}
} // namespace

int remote_command(int argc, char **argv) {
  const bool auth = argc > 2 && std::string_view(argv[argc - 1]) == "--auth";
  if (auth)
    --argc;
  const std::string_view op(argv[1]);
  const bool cloning = op == "clone", pushing = op == "push";
  unsigned depth = 0;
  if (cloning && argc >= 6 && std::string_view(argv[argc - 2]) == "--depth") {
    std::string_view value(argv[argc - 1]);
    auto parsed =
        std::from_chars(value.data(), value.data() + value.size(), depth);
    if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() ||
        !depth || depth > 2147483647)
      throw Error("Invalid clone depth");
    argc -= 2;
  }
  bool unshallow = op == "fetch" && argc >= 5 &&
                   std::string_view(argv[argc - 1]) == "--unshallow";
  if (unshallow)
    --argc;
  if ((argc != 4 && argc != 5) || (pushing && argc != 5))
    throw Error("Expected URL, repository and branch");
  auto root = fs::u8path(argv[cloning ? 3 : 2]);
  Transport http(argv[cloning ? 2 : 3], pushing, auth);
  Advertisement ad(http);
  auto branch = argc == 5 ? std::string(argv[4]) : ad.branch;
  check_branch(branch);
  const auto ref = "refs/heads/" + branch;
  if (cloning)
    clone(root, http, ad, branch, depth);
  else {
    auto repo = Repository::open(root);
    if (repo.common_dir() != repo.git_dir() ||
        (repo.work_tree() && repo.git_dir() != *repo.work_tree() / ".git"))
      throw Error("Network transfer requires repository-local metadata");
    if (repo.object_id_hex_size() != ad.width())
      throw Error("Remote object format differs from repository");
    auto boundary = read_shallow(repo);
    if (pushing && !boundary.empty())
      throw Error("Unshallow before pushing");
    if (unshallow && boundary.empty())
      throw Error("Repository is already complete");
    if (pushing)
      push(repo, http, ad, ref);
    else {
      auto marker = http.marker(ref);
      std::string have;
      auto previous =
          object_storage::read_file(repo.git_dir() / "FETCH_HEAD", 65536);
      if (!unshallow && previous &&
          previous->size() == ad.width() + marker.size() &&
          previous->substr(ad.width()) == marker) {
        have = previous->substr(0, ad.width());
        validate_history(repo, have, {}, boundary);
      }
      std::set<std::string> empty;
      auto pack =
          download(http, ad, ref, have.empty() ? empty : boundary, 0, have);
      receive(repo, ad.refs.at(ref), pack, marker, boundary, false, unshallow);
    }
  }
  return 0;
}
} // namespace minigit
