#pragma once
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>
namespace native_web {
std::string browser_origin(std::string value);
}
struct WebReply {
  long status = 0;
  std::string body, error;
  // Lowercase field names from the final response header block.
  std::map<std::string, std::string> headers;
  // True only for connection setup failures before the request could be sent.
  bool failed_before_connect = false;
};
WebReply native_http(const std::string &url, const std::string &body, const std::vector<std::string> &headers,
                     bool get = false, const std::function<void(const char *, size_t)> &on_bytes = {},
                     const std::function<void()> &on_tick = {}, bool watch_escape = false,
                     bool honor_interrupt = true, long response_timeout = 0);
