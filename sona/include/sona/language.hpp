#pragma once

#include <filesystem>
#include <memory>
#include "sona/calendar.hpp"

namespace sona::lang
{
struct Source {
    std::filesystem::path path;
    std::string           text;
};
struct Span {
    std::shared_ptr<const Source> source;
    size_t                        begin, end;
};
struct Diagnostic {
    Span        span;
    std::string message, help;
    std::string format () const;
};
enum class Form {
    name,
    number,
    string,
    rest,
    list,
    array,
    subdivision,
    tuple,
    keypoints,
    unary,
    binary,
    call,
    construct,
    index,
    field,
    parameter,
    assignment,
    function,
    instrument,
    effect,
    context,
    with,
    import,
    play,
    ret,
    block
};
struct Node {
    Form              form;
    Span              span;
    std::string       text;
    std::vector<Node> children;
};
struct Program {
    std::vector<Node>       statements;
    std::vector<Diagnostic> errors;
    bool                    incomplete = false;
};
Program parse (Source source);
struct Composition {
    Scene scene;
    // time from the start, in nanoseconds; an absent end denotes infinity.
    Pattern                                   events;
    std::optional<Tick>                       musical_end, audible_end;
    std::function<Tick (Tick)>                next_bar;
    std::function<std::optional<Tick> (Tick)> drain_end;
};
struct Evaluation {
    std::shared_ptr<const Composition> composition;
    std::vector<Diagnostic>            errors;
};
Evaluation            evaluate (const std::vector<Node>& statements);
std::filesystem::path library_directory ();
}  // namespace sona::lang
