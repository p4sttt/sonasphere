#include "coordinates.hpp"
#include <charconv>
namespace sona::lsp
{
namespace
{
unsigned
bytes (unsigned char c) {
    return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
}
}  // namespace
Json
position (std::string_view text, size_t end) {
    int64_t line = 0, column = 0;
    for (size_t i = 0; i < std::min (end, text.size());) {
        char ch    = text[i];
        auto width = bytes (ch);
        if (ch == '\n') {
            ++line;
            column = 0;
        } else if (ch != '\r' || i + 1 == text.size() || text[i + 1] != '\n')
            column += width == 4 ? 2 : 1;
        i += width;
    }
    return { { "line", line }, { "character", column } };
}
size_t
offset (std::string_view text, const Json& pos) {
    auto line = pos["line"].number(), column = pos["character"].number();
    if (line < 0 || column < 0)
        throw std::invalid_argument ("negative position");
    size_t i = 0;
    while (line-- > 0) {
        i = text.find ('\n', i);
        if (i == text.npos)
            return text.size();
        ++i;
    }
    while (i < text.size() && column > 0 && text[i] != '\n' &&
           !text.substr (i).starts_with ("\r\n")) {
        auto width = bytes (text[i]);
        column -= width == 4 ? 2 : 1;
        if (column < 0)
            break;
        i += width;
    }
    return i;
}
Json
range (const lang::Span& span) {
    return { { "start", position (span.source->text, span.begin) },
             { "end", position (span.source->text, span.end) } };
}
std::filesystem::path
document_path (const std::string& uri) {
    std::string_view path (uri);
    if (path.starts_with ("file://localhost/"))
        path.remove_prefix (16);
    else if (path.starts_with ("file:///"))
        path.remove_prefix (7);
    else if (path.starts_with ("untitled:"))
        path.remove_prefix (9);
    else
        throw std::invalid_argument ("expected local document URI");
    std::string result;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] != '%') {
            result += path[i];
            continue;
        }
        if (path.size() - i < 3)
            throw std::invalid_argument ("invalid URI escape");
        unsigned value;
        auto     first = path.data() + i + 1;
        auto [end, ec] = std::from_chars (first, first + 2, value, 16);
        if (ec != std::errc{} || end != first + 2 || !value)
            throw std::invalid_argument ("invalid URI escape");
        result += static_cast<char> (value);
        i += 2;
    }
    if (result.empty() || result.find ('\0') != result.npos)
        throw std::invalid_argument ("invalid path");
    return lang::source_path (result);
}
std::string
file_uri (const std::filesystem::path& path) {
    std::string    uri   = "file://";
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char c : path.string()) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            std::string_view ("/-._~").find (c) != std::string_view::npos)
            uri += static_cast<char> (c);
        else {
            uri += '%';
            uri += hex[c >> 4];
            uri += hex[c & 15];
        }
    }
    return uri;
}
}  // namespace sona::lsp
