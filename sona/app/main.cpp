#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <thread>
#include "input.hpp"
#include "sona/files.hpp"

namespace
{
using sona::interrupted;
void
interrupt (int) {
    interrupted = 1;
}
namespace fs = std::filesystem;
using namespace sona::lang;

bool
report (const std::vector<Diagnostic>& diagnostics, const Player* player = nullptr) {
    for (auto& d : diagnostics)
        std::cerr << d.format() << '\n';
    const auto failed = std::ranges::any_of (diagnostics, [] (const auto& d) {
        return !d.warning;
    });
    if (failed && player && player->playing())
        std::cerr << "Previous version is still playing.\n";
    return !failed;
}
bool
player_errors (Player& player) {
    auto errors = player.take_errors();
    for (auto& error : errors)
        std::cerr << "error: " << error << '\n';
    return !errors.empty();
}
struct Revision {
    ino_t        inode{};
    off_t        size{};
    std::int64_t sec{}, nsec{};
    bool         operator== (const Revision&) const = default;
};
Revision
revision (const fs::path& path) {
    struct stat info{};
    if (stat (path.c_str(), &info) != 0)
        return {};
#ifdef __APPLE__
    auto time = info.st_mtimespec;
#else
    auto time = info.st_mtim;
#endif
    return { info.st_ino, info.st_size, time.tv_sec, time.tv_nsec };
}
int
perform (Player& player, Editor& editor, const fs::path& file, bool watch) {
    std::optional<Revision> previous;
    bool                    failed = false;
    do {
        auto current = revision (file);
        if (current != previous) {
            previous    = current;
            auto errors = editor.apply (read_program (file), true);
            if (!report (errors, &player) && !watch)
                return 1;
        }
        failed |= player_errors (player);
        if (!watch && !player.busy())
            break;
        std::this_thread::sleep_for (std::chrono::milliseconds (40));
    } while (!interrupted);
    failed |= player_errors (player);
    return failed ? 1 : 0;
}
void
meta (std::string_view line, Editor& editor, Player& player) {
    auto space = line.find_first_of (" \t\r");
    auto cmd   = line.substr (0, space);
    auto rest  = space == line.npos ? std::string_view{} : line.substr (space);
    auto arg   = rest.find_first_not_of (" \t\r");
    if ((cmd == ":stop" || cmd == ":abort") && arg == rest.npos) {
        auto ok = cmd == ":stop" ? player.stop() : player.abort();
        if (!ok)
            std::cerr << "error: " << ok.error() << '\n';
    } else if (cmd == ":save" || cmd == ":load") {
        auto parsed = parse ({ "<repl>", "path = " + std::string (rest) });
        if (!parsed.errors.empty() || parsed.statements.size() != 1 ||
            parsed.statements[0].children[0].form != Form::string ||
            parsed.statements[0].children[0].text.empty()) {
            std::cerr << "error: expected " << cmd << " \"file.sona\"\n";
            return;
        }
        fs::path path = parsed.statements[0].children[0].text;
        if (cmd == ":load") {
            report (editor.apply (read_program (path), true), &player);
        } else if (auto snapshot = player.sounding()) {
            if (auto ok = save_snapshot (*snapshot, path); !ok)
                std::cerr << "error: " << ok.error() << '\n';
        } else {
            std::cerr << "error: no performance has started; there is no snapshot to save\n";
        }
    } else {
        std::cerr << "error: unknown command '" << cmd << "'\n";
    }
}
}  // namespace
int
main (int argc, char** argv) {
    sona::ConnectionOptions    options;
    std::optional<fs::path>    file, output;
    bool                       watch = false, positional = false;
    std::optional<std::string> midi_port;
    bool                       list_midi = false;
    const char*                usage =
        "usage: sona [--name SERVER] [--midi-clock PORT] [--watch] [file.sona]\n"
        "       sona --list-midi-outputs\n"
        "       sona --render out.wav file.sona\n"
        "interactive commands: play, :stop, :abort, :save \"file.sona\", :load \"file.sona\"\n";
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (!positional && arg == "--")
            positional = true;
        else if (!positional && arg == "--name" && i + 1 < argc)
            options.name = argv[++i];
        else if (!positional && arg == "--list-midi-outputs")
            list_midi = true;
        else if (!positional && arg == "--midi-clock" && !midi_port && i + 1 < argc)
            midi_port = argv[++i];
        else if (!positional && arg == "--watch")
            watch = true;
        else if (!positional && arg == "--render" && !output && i + 1 < argc)
            output = argv[++i];
        else if (!positional && arg == "--help") {
            std::cout << usage;
            return 0;
        } else if (!file && (positional || !arg.starts_with ('-')))
            file = arg;
        else {
            std::cerr << usage;
            return 2;
        }
    }
    if (((watch || output) && !file) || (output && (watch || midi_port)) ||
        (list_midi && argc != 2)) {
        std::cerr << usage;
        return 2;
    }
    if (list_midi) {
        auto ports = sona::midi_outputs();
        if (!ports) {
            std::cerr << "error: " << ports.error() << '\n';
            return 1;
        }
        if (ports->empty())
            std::cout << "No MIDI outputs available.\n";
        for (auto& port : *ports)
            std::cout << port.id << '\t' << port.name << '\n';
        return 0;
    }
    if (output) {
        auto program = read_program (*file);
        if (!report (program.errors))
            return 1;
        auto result = evaluate (program.statements);
        if (!report (result.errors))
            return 1;
        report (result.warnings);
        if (!result.composition) {
            std::cerr << "error: no composition to render; add a top-level play\n";
            return 1;
        }
        if (auto ok = render (*result.composition, *output); !ok) {
            std::cerr << "error: " << ok.error() << '\n';
            return 1;
        }
        return 0;
    }
    std::unique_ptr<sona::MidiOutput> midi;
    if (midi_port) {
        auto result = sona::open_midi_output (*midi_port);
        if (!result) {
            std::cerr << "error: " << result.error() << '\n';
            return 1;
        }
        midi = std::move (*result);
    }
    Player           player (options, std::move (midi));
    Editor           editor (player);
    struct sigaction action{};
    action.sa_handler = interrupt;
    sigemptyset (&action.sa_mask);
    sigaction (SIGINT, &action, nullptr);
    if (file) {
        sigaction (SIGTERM, &action, nullptr);
        return perform (player, editor, *file, watch);
    }
    sona::install_repl_signals();
    try {
        sona::ReplInput reader (player);
        std::string     command;
        for (;;) {
            auto [event, line] = reader.read_line (!command.empty());
            if (event == sona::InputEvent::error)
                return 1;
            if (event == sona::InputEvent::terminate)
                return 0;
            if (event == sona::InputEvent::cancel) {
                if (command.empty() && line.empty())
                    meta (":abort", editor, player);
                command.clear();
                continue;
            }
            bool eof = event == sona::InputEvent::eof;
            if (command.empty() && line.starts_with (':')) {
                reader.remember (line);
                meta (line, editor, player);
            } else if (!eof || !command.empty() || !line.empty()) {
                command += line;
                command += '\n';
                auto parsed = parse ({ "<repl>", command });
                if (parsed.incomplete && !eof)
                    continue;
                reader.remember (command);
                report (editor.apply (parsed), &player);
                command.clear();
            }
            if (eof)
                return 0;
        }
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
