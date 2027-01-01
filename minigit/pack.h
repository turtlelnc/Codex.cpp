#ifndef MINIGIT_PACK_H
#define MINIGIT_PACK_H

#include "object.h"
#include "digest.h"

namespace minigit::object_storage {

constexpr std::size_t max_object = 64 * 1024 * 1024;
std::optional<std::string> read_file(const std::filesystem::path &path, std::size_t max_size);
std::string inflate_exact(std::string_view compressed, std::size_t max_size);
void verify(const Object &object, std::string_view expected_id);
std::optional<Object> read_packed(const std::filesystem::path &objects, std::string_view raw_id);

} // namespace minigit::object_storage

#endif
