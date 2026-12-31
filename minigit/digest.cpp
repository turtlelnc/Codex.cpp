#include "digest.h"
#include "repository.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#endif

#include <memory>

namespace minigit::object_storage {

std::string digest(std::string_view input, std::size_t digest_size, std::string_view suffix) {
  if (digest_size != 20 && digest_size != 32) throw Error("Unsupported Git object digest size");
#ifdef _WIN32
  struct Hash {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE handle = nullptr;
    ~Hash() {
      if (handle) BCryptDestroyHash(handle);
      if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
  } hash;
  std::string output(digest_size, '\0');
  if (BCryptOpenAlgorithmProvider(&hash.algorithm, digest_size == 20 ? BCRYPT_SHA1_ALGORITHM : BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
      BCryptCreateHash(hash.algorithm, &hash.handle, nullptr, 0, nullptr, 0, 0) < 0)
    throw Error("Cannot initialize Git object digest");
  for (const auto bytes : {input, suffix})
    if (!bytes.empty() && (bytes.size() > ULONG_MAX || BCryptHashData(hash.handle,
        reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())), static_cast<ULONG>(bytes.size()), 0) < 0))
      throw Error("Cannot update Git object digest");
  if (BCryptFinishHash(hash.handle, reinterpret_cast<PUCHAR>(output.data()), static_cast<ULONG>(digest_size), 0) < 0)
    throw Error("Cannot compute Git object digest");
  return output;
#else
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
#endif
}

} // namespace minigit::object_storage
