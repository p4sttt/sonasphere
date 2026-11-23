#pragma once

#include <string_view>

namespace bitvm::ctl
{
void monitor (int socket, std::string_view name);
}
