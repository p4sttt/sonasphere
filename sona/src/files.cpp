#include "sona/files.hpp"
#include <algorithm>
#include <fstream>
#include <map>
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
        using Location = std::tuple<const Source*, size_t, size_t>;
        auto location  = [] (const Span& span) {
            return Location{ span.source.get(), span.begin, span.end };
        };
        // a string can reach constructors in different directories. rewrite the earliest
        // expression on its path that all consumers can resolve the same way.
        std::map<Location, std::set<std::string>> uses;
        std::vector<std::string>                  replacements;
        for (const auto& resource : snapshot.resources) {
            const auto& first = resource.expressions.front();
            std::string replacement;
            if (included (resource.owner)) {
                auto old_dir = fs::absolute (resource.owner.source->path).parent_path();
                bool keep    = fs::weakly_canonical (directory) == fs::weakly_canonical (old_dir);
                if (!keep && resource.module && first.source->text[first.begin] != '"')
                    keep = !fs::exists (directory / resource.target.filename()) &&
                           fs::weakly_canonical (resource.target.parent_path()) ==
                               fs::weakly_canonical (library_directory());
                if (!keep)
                    replacement = quote_path (
                        fs::relative (resource.target.parent_path(), directory) /
                        resource.target.filename()
                    );
            }
            for (const auto& expr : resource.expressions)
                if (included (expr))
                    uses[location (expr)].insert (replacement);
            replacements.push_back (std::move (replacement));
        }
        std::set<Location> edited;
        for (size_t i = 0; i < replacements.size(); ++i) {
            if (replacements[i].empty())
                continue;
            const auto& expressions = snapshot.resources[i].expressions;
            auto        expr = std::ranges::find_if (expressions, [&] (const Span& candidate) {
                auto found = uses.find (location (candidate));
                return found != uses.end() && found->second.size() == 1;
            });
            if (expr == expressions.end())
                return std::unexpected (
                    "cannot relocate a dynamic sample path shared by different source directories"
                );
            if (edited.insert (location (*expr)).second)
                edits.push_back ({ *expr, replacements[i] });
        }
        TempFile      tmp (directory);
        std::ofstream out (tmp.path(), std::ios::binary);
        std::ranges::sort (edits, {}, [] (const Edit& e) {
            return std::pair{ e.span.begin, std::numeric_limits<size_t>::max() - e.span.end };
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
