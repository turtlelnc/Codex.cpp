#pragma once
#include <memory>
#include <string>

namespace minigit {
class Ssh {
public:
  Ssh(std::string url, bool push);
  ~Ssh();
  Ssh(const Ssh &) = delete;
  Ssh &operator=(const Ssh &) = delete;
  std::string request(const std::string *body = nullptr) const;

  const std::string url, service;

private:
  struct Session;
  mutable std::unique_ptr<Session> session_;
};
} // namespace minigit
