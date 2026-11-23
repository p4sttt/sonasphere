#include "sona/files.hpp"
#include <algorithm>
#include <fstream>
#include <set>
#include "temp_file.hpp"

namespace sona::lang
{
namespace fs = std::filesystem;
Program
read_program (const fs::path& path) {
    std::ifstream input (path, std::ios::binary);
    if (input) {
        std::string text;
        char        buffer[8192];
        do {
            input.read (buffer, sizeof (buffer));
            text.append (buffer, static_cast<size_t> (input.gcount()));
        } while (input);
        if (input.eof() && !input.bad())
            return parse ({ path, std::move (text) });
    }
    Program program;
    program.errors.push_back (
        { { std::make_shared<Source> (Source{ path, "" }), 0, 0 },
          "cannot read source file",
          "check the path and read permissions" }
    );
    return program;
}
namespace
{
std::string
quote_path (const fs::path& path) {
    std::string result = "\"";
    for (char c : path.string()) {
        if (c == '\n') {
            result += "\\n";
        } else {
            if (c == '\\' || c == '"')
                result += '\\';
            result += c;
        }
    }
    return result + '"';
}
struct Edit {
    Span        span;
    std::string text;
};
bool
contains (const Span& container, const Span& token) {
    return token.source == container.source && token.begin >= container.begin &&
           token.end <= container.end;
}
}  // namespace
Result<void>
save_snapshot (const Snapshot& snapshot, const fs::path& path) {
    try {
        auto              directory = fs::absolute (path).parent_path();
        std::vector<Edit> edits;
        auto              included = [&] (const Span& span) {
            return std::ranges::any_of (snapshot.statements, [&] (const Node& n) {
                return contains (n.span, span);
            });
        };
        std::set<std::tuple<const Source*, size_t, size_t>> edited;
        std::string                                         join;
        for (const auto& resource : snapshot.resources) {
            const auto& span = resource.argument;
            if (!included (span) ||
                !edited.emplace (span.source.get(), span.begin, span.end).second)
                continue;
            auto old_dir = fs::absolute (span.source->path).parent_path();
            auto base    = fs::relative (old_dir, directory);
            if (base == ".")
                continue;
            bool quoted = span.source->text[span.begin] == '"';
            if (resource.module || quoted) {
                if (resource.module && !quoted && path.filename() != resource.target.filename() &&
                    !fs::exists (directory / resource.target.filename()) &&
                    fs::weakly_canonical (resource.target.parent_path()) ==
                        fs::weakly_canonical (library_directory()))
                    continue;
                auto relative = fs::relative (resource.target.parent_path(), directory) /
                                resource.target.filename();
                edits.push_back ({ span, quote_path (relative) });
            } else {
                // keep the whole expression, including indices and function arguments.
                if (join.empty()) {
                    join = "saved_path_join";
                    while (std::ranges::any_of (snapshot.statements, [&] (const Node& n) {
                        return n.span.source->text.find (join) != std::string::npos;
                    }))
                        join += '_';
                }
                edits.push_back (
                    { { span.source, span.begin, span.begin },
                      join + "(" + quote_path (base) + ", " }
                );
                edits.push_back ({ { span.source, span.end, span.end }, ")" });
            }
        }
        TempFile      tmp (directory);
        std::ofstream out (tmp.path(), std::ios::binary);
        if (!join.empty()) {
            auto prelude = library_directory() / "prelude.sona";
            auto module =
                path.filename() == "prelude.sona" || fs::exists (directory / "prelude.sona") ?
                    quote_path (fs::relative (prelude, directory)) :
                    "prelude";
            out << "import " << module << "::path_join as " << join << '\n';
        }
        std::ranges::sort (edits, {}, [] (const Edit& e) {
            return std::pair{ e.span.begin, e.span.end };
        });
        // associate intervening whitespace and comments with the following declaration.
        // repl edits can retain just a subset of a file's original statements.
        const Source* previous     = nullptr;
        size_t        previous_end = 0;
        for (auto& n : snapshot.statements) {
            auto        source = n.span.source.get();
            const auto& ends   = source->statement_ends;
            auto        it     = std::ranges::lower_bound (ends, n.span.end);
            auto        pos    = it == ends.begin() ? 0 : it[-1];
            auto        end =
                it != ends.end() && std::next (it) == ends.end() ? source->text.size() : n.span.end;
            if (previous && (source != previous || previous_end != pos))
                out << '\n';
            for (auto& edit : edits) {
                if (edit.span.begin < pos || !contains (n.span, edit.span))
                    continue;
                out << std::string_view (source->text).substr (pos, edit.span.begin - pos)
                    << edit.text;
                pos = edit.span.end;
            }
            out << std::string_view (source->text).substr (pos, end - pos);
            previous     = source;
            previous_end = end;
        }
        out.close();
        if (!out)
            return std::unexpected ("cannot write snapshot '" + path.string() + "'");
        fs::rename (tmp.path(), path);
        return {};
    } catch (const std::system_error& e) {
        return std::unexpected (e.what());
    }
}
}  // namespace sona::lang
