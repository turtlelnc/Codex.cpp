#ifndef MINIGIT_DIGEST_H
#define MINIGIT_DIGEST_H

#include <string>
#include <string_view>

namespace minigit::object_storage {

// Return the 20-byte SHA-1 or 32-byte SHA-256 digest used by Git storage.
std::string digest(std::string_view input, std::size_t digest_size, std::string_view suffix = {});

} // namespace minigit::object_storage

#endif
