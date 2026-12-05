#include <algorithm>
#include <cstdint>
#include <sstream>
#include "sona/language.hpp"

namespace sona::lang
{
std::string
Diagnostic::format () const {
    const auto& s     = span.source->text;
    auto        start = span.begin ? s.rfind ('\n', span.begin - 1) : std::string::npos;
    start             = start == std::string::npos ? 0 : start + 1;
    auto stop         = s.find ('\n', start);
    if (stop == std::string::npos)
        stop = s.size();
    auto line  = 1 + std::count (s.begin(), s.begin() + start, '\n');
    auto width = [] (std::string_view v) {
        return std::count_if (v.begin(), v.end(), [] (unsigned char c) {
            return (c & 0xc0) != 0x80;
        });
    };
    auto               col    = width (std::string_view (s).substr (start, span.begin - start));
    auto               digits = std::to_string (line);
    auto               margin = std::string (digits.size(), ' ');
    std::ostringstream out;
    out << (warning ? "warning: " : "error: ") << message << "\n --> " << span.source->path.string()
        << ':' << line << ':' << col + 1 << "\n"
        << margin << " |\n"
        << line << " | " << s.substr (start, stop - start) << "\n"
        << margin << " | " << std::string (col, ' ')
        << std::string (
               std::max<ptrdiff_t> (
                   1,
                   width (
                       std::string_view (s)
                           .substr (span.begin, std::min (stop, span.end) - span.begin)
                   )
               ),
               '^'
           );
    if (!note.empty())
        out << "\n" << margin << " = note: " << note;
    if (!help.empty())
        out << "\n" << margin << " = help: " << help;
    return out.str();
}
namespace
{
enum class Kind {
    word,
    number,
    string,
    symbol,
    newline,
    eof
};
struct Token {
    Kind        kind;
    std::string text;
    size_t      begin, end;
};
struct Fault {};
bool
letter (char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool
digit (char c) {
    return c >= '0' && c <= '9';
}
std::optional<size_t>
invalid_utf8 (std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        auto begin = i;
        auto lead  = static_cast<unsigned char> (s[i++]);
        if (lead < 128)
            continue;
        unsigned count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (lead < 0xc2 || lead > 0xf4 || s.size() - i < count)
            return begin;
        uint32_t code = lead & (0x3f >> count);
        for (unsigned j = 0; j < count; ++j) {
            auto next = static_cast<unsigned char> (s[i++]);
            if ((next & 0xc0) != 0x80)
                return begin;
            code = (code << 6) | (next & 0x3f);
        }
        if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
            (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
            return begin;
    }
    return {};
}
class Parser {
    std::shared_ptr<Source> source_;
    Program                 result_;
    std::vector<Token>      tokens_;
    size_t                  pos_ = 0, depth_ = 0;
    void
    issue (size_t a, size_t b, std::string s) {
        result_.errors.push_back ({ { source_, a, b }, std::move (s), {} });
    }
    void
    lex () {
        const auto& s = source_->text;
        for (size_t i = 0; i < s.size();) {
            auto a   = i;
            char c   = s[i++];
            auto add = [&] (Kind k) {
                tokens_.push_back ({ k, s.substr (a, i - a), a, i });
            };
            if (c == ' ' || c == '\r' || c == '\t')
                continue;
            if (c == '\n') {
                add (Kind::newline);
                continue;
            }
            if (c == '/' && i < s.size() && s[i] == '/') {
                i = s.find ('\n', i);
                if (i == std::string::npos)
                    i = s.size();
                continue;
            }
            if (c == '/' && i < s.size() && s[i] == '*') {
                ++i;
                auto end = s.find ("*/", i);
                if (end == std::string::npos) {
                    issue (a, s.size(), "unterminated block comment");
                    result_.incomplete = true;
                    break;
                }
                auto nl = s.find ('\n', i);
                if (nl < end)
                    tokens_.push_back ({ Kind::newline, "\n", nl, nl + 1 });
                i = end + 2;
                continue;
            }
            if (letter (c)) {
                if (c >= 'A' && c <= 'G') {
                    auto j = i;
                    if (j < s.size() && (s[j] == '#' || s[j] == 'b'))
                        ++j;
                    if (j < s.size() && s[j] == '-')
                        ++j;
                    if (j < s.size() && digit (s[j]))
                        i = j;
                }
                while (i < s.size() && (letter (s[i]) || digit (s[i])))
                    ++i;
                add (Kind::word);
                continue;
            }
            if (digit (c)) {
                while (i < s.size() && digit (s[i]))
                    ++i;
                if (i + 1 < s.size() && s[i] == '.' && digit (s[i + 1])) {
                    ++i;
                    while (i < s.size() && digit (s[i]))
                        ++i;
                }
                if (i < s.size() && s[i] == '_') {
                    ++i;
                    while (i < s.size() && letter (s[i]))
                        ++i;
                }
                add (Kind::number);
                continue;
            }
            if (c == '"') {
                std::string data;
                bool        closed = false;
                while (i < s.size()) {
                    char ch = s[i++];
                    if (ch == '"') {
                        closed = true;
                        break;
                    }
                    if (ch == '\\' && i < s.size()) {
                        ch = s[i++];
                        if (ch == 'n')
                            ch = '\n';
                        else if (ch != '\\' && ch != '"')
                            issue (i - 2, i, "unknown string escape");
                    }
                    data += ch;
                }
                if (!closed) {
                    issue (a, i, "unterminated string");
                    result_.incomplete = true;
                }
                tokens_.push_back ({ Kind::string, std::move (data), a, i });
                continue;
            }
            if (c == ':' && i < s.size() && s[i] == ':')
                ++i;
            if (std::string_view ("+-*/()[]{},=:").find (c) == std::string_view::npos) {
                while (i < s.size() && (static_cast<unsigned char> (s[i]) & 0xc0) == 0x80)
                    ++i;
                issue (a, i, "unexpected character");
            }
            add (Kind::symbol);
        }
        tokens_.push_back ({ Kind::eof, {}, s.size(), s.size() });
    }
    const Token&
    t (size_t n = 0) const {
        return tokens_[std::min (pos_ + n, tokens_.size() - 1)];
    }
    bool
    at (std::string_view s) const {
        return (t().kind == Kind::word || t().kind == Kind::symbol) && t().text == s;
    }
    bool
    eat (std::string_view s) {
        if (!at (s))
            return false;
        ++pos_;
        return true;
    }
    void
    lines () {
        while (t().kind == Kind::newline)
            ++pos_;
    }
    [[noreturn]] void
    fail (std::string message) {
        issue (t().begin, t().end, std::move (message));
        result_.incomplete = t().kind == Kind::eof;
        throw Fault{};
    }
    void
    need (std::string_view s) {
        if (!eat (s))
            fail ("expected '" + std::string (s) + "'");
    }
    std::string
    word () {
        if (t().kind != Kind::word)
            fail ("expected a name");
        return tokens_[pos_++].text;
    }
    Span
    spelling () const {
        const auto& token = tokens_[pos_ - 1];
        return { source_, token.begin, token.end };
    }
    Node
    path () {
        auto begin  = t().begin;
        auto name   = word();
        auto result = node (Form::name, begin, name);
        result.identifiers.push_back (spelling());
        while (eat ("::")) {
            result.text += "::";
            if (t().kind != Kind::word) {
                issue (t().begin, t().end, "expected a name");
                result_.incomplete |= t().kind == Kind::eof;
                auto end = spelling().end;
                result.identifiers.push_back ({ source_, end, end });
                result.span.end = end;
                break;
            }
            result.text += word();
            result.identifiers.push_back (spelling());
            result.span.end = spelling().end;
        }
        return result;
    }
    Node
    node (
        Form              f,
        size_t            begin,
        std::string       name     = {},
        std::vector<Node> children = {},
        std::vector<Span> names    = {}
    ) {
        return { f,
                 { source_,
                   begin,
                   children.empty() ? spelling().end :
                                      std::max (spelling().end, children.back().span.end) },
                 std::move (name),
                 std::move (children),
                 std::move (names) };
    }
    enum class Items {
        expr,
        cells,
        args,
        params
    };
    std::vector<Node>
    items (std::string_view close, Items mode) {
        std::vector<Node> v;
        lines();
        while (!eat (close)) {
            if (t().kind == Kind::eof) {
                issue (t().begin, t().end, "expected '" + std::string (close) + "'");
                result_.incomplete = true;
                break;
            }
            auto a = t().begin;
            if (mode == Items::params) {
                auto              name = word();
                auto              id   = spelling();
                std::vector<Node> parts;
                if (eat (":")) {
                    parts.push_back (path());
                }
                bool def = eat ("=");
                if (def) {
                    lines();
                    parts.push_back (expr (0, true));
                }
                auto p = node (Form::parameter, a, name, std::move (parts), { id });
                if (def)
                    p.children.back() = Node{ Form::field,
                                              p.children.back().span,
                                              {},
                                              { std::move (p.children.back()) } };
                v.push_back (std::move (p));
            } else if (mode == Items::args && t().kind == Kind::word &&
                       t (1).kind == Kind::symbol && t (1).text == "=") {
                auto name = word();
                auto id   = spelling();
                need ("=");
                lines();
                auto value = expr (0, true);
                v.push_back (node (Form::field, a, name, { std::move (value) }, { id }));
            } else {
                auto next = pos_ + 1;
                while (next < tokens_.size() && tokens_[next].kind == Kind::newline)
                    ++next;
                if (mode == Items::cells && at ("-") && next < tokens_.size() &&
                    (tokens_[next].text == "," || tokens_[next].text == close)) {
                    ++pos_;
                    v.push_back (node (Form::rest, a));
                } else
                    v.push_back (expr (0, true));
            }
            lines();
            if (eat (close))
                break;
            if (t().kind == Kind::eof)
                continue;
            need (",");
            lines();
        }
        return v;
    }
    Node
    body () {
        auto a = t().begin;
        need ("{");
        auto v = statements (true);
        if (t().kind == Kind::eof) {
            issue (t().begin, t().end, "expected '}'");
            result_.incomplete = true;
            return { Form::block, { source_, a, t().end }, {}, std::move (v) };
        }
        need ("}");
        return node (Form::block, a, {}, std::move (v));
    }
    Node
    atom (bool enclosed) {
        auto a = t().begin;
        if (eat ("-")) {
            lines();
            auto e = expr (3, enclosed);
            return node (Form::unary, a, "-", { std::move (e) });
        }
        if (eat ("(")) {
            auto v = items (")", Items::expr);
            if (v.empty())
                fail ("expected an expression");
            if (v.size() == 1)
                return std::move (v[0]);
            return node (Form::tuple, a, {}, std::move (v));
        }
        if (eat ("[")) {
            auto v = items ("]", Items::cells);
            return node (Form::list, a, {}, std::move (v));
        }
        for (auto [s, f] : { std::pair{ "array", Form::array },
                             { "sub", Form::subdivision },
                             { "keypoints", Form::keypoints } }) {
            if (eat (s)) {
                bool sub = f == Form::subdivision;
                need (sub ? "{" : "[");
                auto v = items (sub ? "}" : "]", sub ? Items::cells : Items::expr);
                return node (f, a, {}, std::move (v));
            }
        }
        if (eat ("with")) {
            auto kit = path();
            auto b   = body();
            return node (Form::with, a, kit.text, { std::move (b) }, std::move (kit.identifiers));
        }
        auto k = t().kind;
        if (k == Kind::number || k == Kind::string) {
            auto s = tokens_[pos_++].text;
            return node (k == Kind::number ? Form::number : Form::string, a, s);
        }
        return path();
    }
    Node
    expr (int min = 0, bool enclosed = false) {
        if (++depth_ > 256)
            fail ("expression nesting is too deep");
        struct Guard {
            size_t& depth;
            ~Guard () {
                --depth;
            }
        } guard{ depth_ };
        auto e = atom (enclosed);
        auto a = e.span.begin;
        for (;;) {
            if (enclosed)
                lines();
            if (at ("{") || at ("(")) {
                bool call = eat ("(");
                if (!call)
                    need ("{");
                auto v = items (call ? ")" : "}", Items::args);
                v.insert (v.begin(), std::move (e));
                e = node (call ? Form::call : Form::construct, a, {}, std::move (v));
            } else if (eat ("[")) {
                lines();
                auto i = expr (0, true);
                lines();
                need ("]");
                e = node (Form::index, a, {}, { std::move (e), std::move (i) });
            } else
                break;
        }
        for (;;) {
            if (enclosed)
                lines();
            int p = (at ("+") || at ("-")) ? 1 : (at ("*") || at ("/")) ? 2 : 0;
            if (!p || p < min)
                break;
            auto op = tokens_[pos_++].text;
            lines();
            auto r = expr (p + 1, enclosed);
            e      = node (Form::binary, a, op, { std::move (e), std::move (r) });
        }
        return e;
    }
    Node
    statement () {
        auto a = t().begin;
        for (auto [s, f] : { std::pair{ "fn", Form::function },
                             { "inst", Form::inst },
                             { "source", Form::source },
                             { "process", Form::process },
                             { "effect", Form::effect } }) {
            if (eat (s)) {
                auto name = word();
                auto id   = spelling();
                need ("(");
                auto v = items (")", Items::params);
                lines();
                v.push_back (body());
                return node (f, a, name, std::move (v), { id });
            }
        }
        if (eat ("import")) {
            auto first  = t();
            auto quoted = first.kind == Kind::string;
            if (quoted)
                ++pos_;
            std::string name = quoted ? std::filesystem::path (first.text).stem().string() : word();
            std::vector<Node> parts{
                node (quoted ? Form::string : Form::name, first.begin, first.text)
            };
            while (eat ("::")) {
                auto begin = t().begin;
                if (t().kind != Kind::word) {
                    issue (begin, t().end, "expected a name");
                    result_.incomplete |= t().kind == Kind::eof;
                    auto end = spelling().end;
                    parts.push_back ({ Form::name, { source_, end, end }, {}, {} });
                    break;
                }
                name = word();
                parts.push_back (node (Form::name, begin, name));
            }
            auto id = spelling();
            if (eat ("as")) {
                name = word();
                id   = spelling();
            } else if (name.empty() || !letter (name.front()) ||
                       !std::ranges::all_of (name, [] (char c) {
                           return letter (c) || digit (c);
                       }))
                fail ("give this module a name with 'as'");
            return node (Form::import, a, name, std::move (parts), { id });
        }
        if (at ("play") || at ("ret")) {
            auto f = eat ("play") ? Form::play : Form::ret;
            if (f == Form::ret)
                need ("ret");
            lines();
            auto v = expr();
            return node (f, a, {}, { std::move (v) });
        }
        if (eat ("with")) {
            auto p = path();
            need ("as");
            auto name = word();
            auto id   = spelling();
            auto b    = body();
            return node (Form::context, a, name, { std::move (p), std::move (b) }, { id });
        }
        auto name = word();
        auto id   = spelling();
        need ("=");
        lines();
        auto v = expr();
        return node (Form::assignment, a, name, { std::move (v) }, { id });
    }
    std::vector<Node>
    statements (bool block) {
        std::vector<Node> v;
        lines();
        while (t().kind != Kind::eof && !(block && at ("}"))) {
            auto before = pos_;
            try {
                v.push_back (statement());
                if (t().kind != Kind::eof && t().kind != Kind::newline && !(block && at ("}")))
                    fail ("expected a newline between statements");
            } catch (Fault&) {
                while (t().kind != Kind::eof && t().kind != Kind::newline && !(block && at ("}")))
                    ++pos_;
            }
            if (pos_ == before && t().kind != Kind::eof)
                ++pos_;
            lines();
        }
        return v;
    }

public:
    explicit Parser (Source s) : source_ (std::make_shared<Source> (std::move (s))) {}
    Program
    run () {
        if (auto bad = invalid_utf8 (source_->text)) {
            issue (*bad, *bad + 1, "source is not valid UTF-8");
            return std::move (result_);
        }
        lex();
        result_.statements = statements (false);
        for (const auto& statement : result_.statements)
            source_->statement_ends.push_back (statement.span.end);
        return std::move (result_);
    }
};
}  // namespace
Program
parse (Source source) {
    return Parser (std::move (source)).run();
}
}  // namespace sona::lang
