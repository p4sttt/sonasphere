#include <algorithm>
#include <charconv>
#include <iostream>
#include <set>
#include "coordinates.hpp"
#include "symbols.hpp"

namespace sona::lsp
{
namespace
{
using namespace lang;
void
send (Json message) {
    message.put ("jsonrpc", "2.0");
    auto body = message.dump();
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body << std::flush;
}
void
failure (Json id, int code, const std::string& message) {
    send ({ { "id", id }, { "error", { { "code", code }, { "message", message } } } });
}
std::optional<std::string>
frame () {
    std::string           line;
    std::optional<size_t> length;
    while (std::getline (std::cin, line)) {
        if (line.ends_with ('\r'))
            line.pop_back();
        if (line.empty())
            break;
        auto colon = line.find (':');
        if (colon == line.npos)
            throw std::runtime_error ("invalid header");
        auto key = line.substr (0, colon);
        std::ranges::transform (key, key.begin(), [] (unsigned char c) {
            return static_cast<char> (std::tolower (c));
        });
        if (key != "content-length")
            continue;
        auto start = line.find_first_not_of (" \t", colon + 1);
        if (start == line.npos || length)
            throw std::runtime_error ("invalid length");
        size_t n;
        auto [ptr, ec] = std::from_chars (line.data() + start, line.data() + line.size(), n);
        if (ec != std::errc{} || ptr != line.data() + line.size() || n > 64 * 1024 * 1024)
            throw std::runtime_error ("invalid length");
        length = n;
    }
    if (!std::cin && !length)
        return {};
    if (!length)
        throw std::runtime_error ("missing length");
    std::string body (*length, '\0');
    if (!std::cin.read (body.data(), body.size()))
        throw std::runtime_error ("truncated body");
    return body;
}
struct Document {
    std::filesystem::path path;
    int64_t               version;
    Program               program;
};
class Server {
    bool                            initialized_ = false, shutdown_ = false;
    std::map<std::string, Document> documents_;
    SourceBuffers                   buffers_;

    std::string
    uri_for (const std::filesystem::path& path) const {
        for (auto& [uri, doc] : documents_)
            if (doc.path == path)
                return uri;
        return file_uri (path);
    }
    Json
    location (const Span& span) const {
        return { { "uri", uri_for (span.source->path) }, { "range", range (span) } };
    }
    void
    publish (const std::string& uri, Json diagnostics, int64_t version) const {
        send (
            { { "method", "textDocument/publishDiagnostics" },
              { "params",
                { { "uri", uri }, { "version", version }, { "diagnostics", diagnostics } } } }
        );
    }
    void
    diagnose () {
        for (auto& [uri, doc] : documents_) {
            const auto& program = doc.program;
            auto        evaluated =
                program.errors.empty() ? evaluate (program.statements, buffers_) : Evaluation{};
            auto diagnostics = Json::array();
            auto messages = program.errors.empty() ? std::move (evaluated.errors) : program.errors;
            messages.insert (messages.end(), evaluated.warnings.begin(), evaluated.warnings.end());
            for (const auto& d : messages) {
                auto span = d.span;
                auto msg  = d.message;
                if (!d.note.empty())
                    msg += "\n" + d.note;
                if (!d.help.empty())
                    msg += "\n" + d.help;
                if (span.source->path != doc.path) {
                    msg = span.source->path.string() + ": " + msg;
                    std::set<std::filesystem::path> seen;
                    while (span.source->path != doc.path &&
                           seen.insert (span.source->path).second) {
                        auto it =
                            std::ranges::find_if (evaluated.resources, [&] (const ResourceUse& r) {
                                return r.module && r.target == span.source->path;
                            });
                        if (it == evaluated.resources.end())
                            break;
                        span = it->argument;
                    }
                    if (span.source->path != doc.path)
                        span = { std::make_shared<Source> (Source{ doc.path, "" }), 0, 0 };
                }
                diagnostics.append (
                    { { "range", range (span) },
                      { "message", msg },
                      { "severity", d.warning ? 2 : 1 },
                      { "source", "sona" } }
                );
            }
            publish (uri, diagnostics, doc.version);
        }
    }
    void
    update (const std::string& uri, const Json& p, bool opening) {
        auto        info    = p["textDocument"];
        auto        path    = document_path (uri);
        auto        version = info["version"].number();
        std::string text;
        if (opening)
            text = info["text"].string();
        else {
            auto it = documents_.find (uri);
            if (it == documents_.end() || version <= it->second.version)
                return;
            text         = buffers_.at (path);
            auto changes = p["contentChanges"];
            for (size_t i = 0; i < changes.count(); ++i) {
                auto edit = changes.item (i);
                if (!edit.has ("range"))
                    text = edit["text"].string();
                else {
                    auto r     = edit["range"];
                    auto first = offset (text, r["start"]), last = offset (text, r["end"]);
                    if (last < first)
                        throw std::invalid_argument ("reversed edit");
                    text.replace (first, last - first, edit["text"].string());
                }
            }
        }
        auto program   = parse ({ path, text });
        buffers_[path] = std::move (text);
        documents_.insert_or_assign (uri, Document{ path, version, std::move (program) });
        diagnose();
    }

public:
    std::optional<int>
    dispatch (const Json& request) {
        const auto id    = request["id"];
        bool       reply = request.has ("id");
        auto       p     = request["params"];
        try {
            auto method = request["method"].string();
            if (method == "exit")
                return shutdown_ ? 0 : 1;
            Json result;
            if (method == "initialize" && !initialized_) {
                initialized_  = true;
                auto triggers = Json::array();
                for (auto trigger : { ":", "{", "(", "[", "," })
                    triggers.append (trigger);
                result = { { "capabilities",
                             { { "positionEncoding", "utf-16" },
                               { "textDocumentSync", { { "openClose", true }, { "change", 2 } } },
                               { "completionProvider", { { "triggerCharacters", triggers } } },
                               { "definitionProvider", true } } },
                           { "serverInfo", { { "name", "sona-lsp" } } } };
            } else if (!initialized_ || shutdown_ || method == "initialize") {
                if (reply)
                    failure (id, initialized_ ? -32600 : -32002, "invalid server state");
                return {};
            } else if (method == "shutdown")
                shutdown_ = true;
            else if (method == "textDocument/didOpen" || method == "textDocument/didChange")
                update (p["textDocument"]["uri"].string(), p, method == "textDocument/didOpen");
            else if (method == "textDocument/didClose") {
                auto uri = p["textDocument"]["uri"].string();
                auto it  = documents_.find (uri);
                if (it != documents_.end()) {
                    publish (uri, Json::array(), it->second.version);
                    buffers_.erase (it->second.path);
                    documents_.erase (it);
                    diagnose();
                }
            } else if (method == "textDocument/completion" || method == "textDocument/definition") {
                auto it = documents_.find (p["textDocument"]["uri"].string());
                if (it != documents_.end()) {
                    auto& doc = it->second;
                    auto  at  = offset (buffers_.at (doc.path), p["position"]);

                    if (method == "textDocument/completion") {
                        auto hit = complete ({ doc.path, buffers_.at (doc.path) }, at, buffers_);
                        result   = Json::array();
                        for (const auto& [name, item] : hit.completions) {
                            Json entry = { { "label", name }, { "kind", item.kind } };
                            if (item.kind == 5)
                                entry.put ("sortText", "0" + name);
                            if (!item.detail.empty())
                                entry.put ("detail", item.detail);
                            if (!item.insert_text.empty())
                                entry.put ("insertText", item.insert_text);
                            if (item.import_fx) {
                                auto        changes = Json::array();
                                Json        start   = { { "line", 0 }, { "character", 0 } };
                                const auto& text    = buffers_.at (doc.path);
                                auto        newline =
                                    text.find ("\r\n") == std::string::npos ? "\n" : "\r\n";
                                changes.append (
                                    { { "range", { { "start", start }, { "end", start } } },
                                      { "newText", std::string ("import fx") + newline } }
                                );
                                entry.put ("additionalTextEdits", changes);
                            }
                            result.append (entry);
                        }
                    } else {
                        auto hit = symbols (doc.program, at, buffers_);
                        if (hit.definition)
                            result = location (*hit.definition);
                    }
                }
            } else {
                if (reply)
                    failure (id, -32601, "method not found");
                return {};
            }
            if (reply)
                send ({ { "id", id }, { "result", result } });
        } catch (const std::exception& e) {
            if (reply)
                failure (id, -32602, e.what());
            else
                std::cerr << "sona-lsp: " << e.what() << '\n';
        }
        return {};
    }
};
}  // namespace
}  // namespace sona::lsp
int
main () {
    using namespace sona::lsp;
    try {
        Server server;
        while (auto body = frame()) {
            try {
                if (auto code = server.dispatch (Json::parse (*body)))
                    return *code;
            } catch (const std::invalid_argument& e) {
                failure ({}, -32700, e.what());
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "sona-lsp: " << e.what() << '\n';
    }
    return 1;
}
