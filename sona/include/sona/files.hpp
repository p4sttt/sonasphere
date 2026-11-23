#pragma once
#include "sona/live.hpp"

namespace sona::lang
{
Program      read_program (const std::filesystem::path& path);
Result<void> save_snapshot (const Snapshot& snapshot, const std::filesystem::path& path);
Result<void> render (const Composition& composition, const std::filesystem::path& output);
}  // namespace sona::lang
