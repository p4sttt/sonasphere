#pragma once
#include "sona/language.hpp"

namespace sona::lsp
{
struct Symbols {
    std::map<std::string, int> completions;
    std::optional<lang::Span>  definition;
};
Symbols symbols (const lang::Program&, size_t offset, const lang::SourceBuffers&);
}  // namespace sona::lsp
