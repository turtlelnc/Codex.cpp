#include "digest.h"
#include "repository.h"

#include <openssl/evp.h>

#include <memory>

namespace minigit::object_storage {

std::string digest(std::string_view input, std::size_t digest_size, std::string_view suffix) {
  if (digest_size != 20 && digest_size != 32) throw Error("Unsupported Git object digest size");
  const auto *algorithm = digest_size == 20 ? EVP_sha1() : EVP_sha256();
  using Context = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
  Context context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  unsigned char output[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (!context || EVP_DigestInit_ex(context.get(), algorithm, nullptr) != 1 ||
      EVP_DigestUpdate(context.get(), input.data(), input.size()) != 1 ||
      (!suffix.empty() && EVP_DigestUpdate(context.get(), suffix.data(), suffix.size()) != 1) ||
      EVP_DigestFinal_ex(context.get(), output, &length) != 1 || length != digest_size)
    throw Error("Cannot compute Git object digest");
  return std::string(reinterpret_cast<const char *>(output), length);
}

} // namespace minigit::object_storage
