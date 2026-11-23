#pragma once
#include "value.hpp"
namespace sona::lang
{
// check the body before specialization, including constraints on unannotated parameters.
using ResolveName = std::function<V (const Node&)>;
void check_function (const Node&, const ResolveName&);
}  // namespace sona::lang
