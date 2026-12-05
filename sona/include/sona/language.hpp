#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include "sona/calendar.hpp"

namespace sona::lang
{
struct Source {
    std::filesystem::path path;
    std::string           text;
    std::vector<size_t>   statement_ends{};
};
struct Span {
    std::shared_ptr<const Source> source;
    size_t                        begin, end;
};
struct Diagnostic {
    Span        span;
    std::string message, help;
    bool        warning = false;
    std::string note{};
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
    inst,
    source,
    process,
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
    // spelling of a declaration or each component of a qualified reference.
    std::vector<Span> identifiers{};
};
struct Program {
    std::vector<Node>       statements;
    std::vector<Diagnostic> errors;
    bool                    incomplete = false;
};
Program parse (Source source);
struct PulseGrid {
    struct Segment {
        long double seconds, pulse, period;
    };
    std::vector<Segment> segments;
    Tick                 time_at (long double pulse) const;
    long double          position_at (Tick time) const;
};
struct Composition {
    PulseGrid pulses;
    Scene     scene;
    // time from the start, in nanoseconds; an absent end denotes infinity.
    Pattern             events;
    std::optional<Tick> musical_end, audible_end;
    std::optional<Tick>
    end () const {
        if (!audible_end)
            return {};
        return std::max (musical_end.value_or (0), *audible_end);
    }
    std::function<Tick (Tick)>                next_bar;
    std::function<std::optional<Tick> (Tick)> drain_end;
};
struct ResourceUse {
    Span                  argument;
    std::filesystem::path target;
    bool                  module;
};
struct Evaluation {
    std::shared_ptr<const Composition> composition;
    std::vector<Diagnostic>            errors;
    std::vector<ResourceUse>           resources{};
    std::vector<Diagnostic>            warnings{};
};
using SourceBuffers = std::map<std::filesystem::path, std::string>;
std::filesystem::path             source_path (const std::filesystem::path& path);
std::filesystem::path             module_path (const Node& import, const SourceBuffers& buffers);
std::span<const std::string_view> native_names ();
const std::vector<std::string>*   native_parameters (std::string_view name);
std::optional<Program>
module_program (const std::filesystem::path& path, const SourceBuffers& buffers);
Evaluation evaluate (const std::vector<Node>& statements, const SourceBuffers& buffers = {});
std::filesystem::path executable_directory ();
std::filesystem::path library_directory ();
}  // namespace sona::lang
