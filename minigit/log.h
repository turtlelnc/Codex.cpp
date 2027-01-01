#ifndef MINIGIT_LOG_H
#define MINIGIT_LOG_H

#include "repository.h"

namespace minigit {

struct LogEntry {
  std::string id, summary;
};

std::vector<LogEntry> read_log(const Repository &repository,
                               std::string_view reference, std::size_t limit);

} // namespace minigit

#endif
