#pragma once
#include "value.hpp"
namespace sona::lang
{
// check the body before specialization, including constraints on unannotated parameters.
using ResolveName = std::function<V (const Node&)>;
using CheckSample = std::function<void (V, const Span&, const Span&)>;
void check_function (const Node&, const ResolveName&, const CheckSample&);
}  // namespace sona::lang
