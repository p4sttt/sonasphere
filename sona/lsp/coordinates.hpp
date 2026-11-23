#pragma once
#include "json.hpp"
#include "sona/language.hpp"

namespace sona::lsp
{
Json                  position (std::string_view text, size_t offset);
size_t                offset (std::string_view text, const Json& position);
Json                  range (const lang::Span&);
std::filesystem::path document_path (const std::string& uri);
std::string           file_uri (const std::filesystem::path& path);
}  // namespace sona::lsp
