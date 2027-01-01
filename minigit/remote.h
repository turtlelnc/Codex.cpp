#pragma once
#include "repository.h"

namespace minigit {
// Smart HTTP is an explicit standalone CLI operation, outside Agent workers.
int remote_command(int argc, char **argv);
} // namespace minigit
