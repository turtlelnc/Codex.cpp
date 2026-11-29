#pragma once

#include "core_api.h"
#include <filesystem>
#include <functional>
#include <string>

using SuiteProgress = std::function<void(const std::string& stage, const std::string& line)>;

std::string RunAcceptance(const std::filesystem::path& resources,
                          const std::filesystem::path& temporaryDirectory,
                          codex::CancelToken& cancel, const SuiteProgress& progress);

std::vector<uint8_t> RunAuthoredPlugin(const std::filesystem::path& resources,
                                       const std::filesystem::path& temporaryDirectory,
                                       const std::string& source, codex::CancelToken& cancel,
                                       const SuiteProgress& progress);
