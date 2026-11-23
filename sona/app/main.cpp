#include <poll.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <thread>
#include "sona/files.hpp"

namespace
{
volatile std::sig_atomic_t interrupted = 0;
void
interrupt (int) {
    interrupted = 1;
}
class Terminal {
    termios original_{};

public:
    bool interactive = false;
    Terminal () {
        if (isatty (STDIN_FILENO) && tcgetattr (STDIN_FILENO, &original_) == 0) {
            auto mode = original_;
            mode.c_lflag &= ~(ICANON | ECHO);
            mode.c_cc[VMIN]  = 1;
            mode.c_cc[VTIME] = 0;
            interactive      = tcsetattr (STDIN_FILENO, TCSANOW, &mode) == 0;
        }
    }
    ~Terminal () {
        if (interactive)
            tcsetattr (STDIN_FILENO, TCSANOW, &original_);
    }
};
namespace fs = std::filesystem;
using namespace sona::lang;

bool
report (const std::vector<Diagnostic>& diagnostics, const Player* player = nullptr) {
    for (auto& d : diagnostics)
        std::cerr << d.format() << '\n';
    if (!diagnostics.empty() && player && player->playing())
        std::cerr << "Previous version is still playing.\n";
    return diagnostics.empty();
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
    sona::ConnectionOptions options;
    std::optional<fs::path> file, output;
    bool                    watch = false, positional = false;
    const char*             usage =
        "usage: sona [--name SERVER] [--watch] [file.sona]\n"
        "       sona --render out.wav file.sona\n"
        "interactive commands: play, :stop, :abort, :save \"file.sona\", :load \"file.sona\"\n";
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (!positional && arg == "--")
            positional = true;
        else if (!positional && arg == "--name" && i + 1 < argc)
            options.name = argv[++i];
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
    if (((watch || output) && !file) || (watch && output)) {
        std::cerr << usage;
        return 2;
    }
    if (output) {
        auto program = read_program (*file);
        if (!report (program.errors))
            return 1;
        auto result = evaluate (program.statements);
        if (!report (result.errors))
            return 1;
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
    Player           player (options);
    Editor           editor (player);
    struct sigaction action{};
    action.sa_handler = interrupt;
    sigemptyset (&action.sa_mask);
    sigaction (SIGINT, &action, nullptr);
    if (file) {
        sigaction (SIGTERM, &action, nullptr);
        return perform (player, editor, *file, watch);
    }
    Terminal    terminal;
    std::string input, line;
    auto        prompt = [&] {
        if (terminal.interactive)
            std::cout << (input.empty() ? "sona> " : "....> ") << std::flush;
    };
    auto submit = [&] (bool eof = false) {
        if (input.empty() && line.starts_with (':')) {
            meta (line, editor, player);
            line.clear();
            return;
        }
        input += line;
        input += '\n';
        line.clear();
        auto parsed = sona::lang::parse ({ "<repl>", input });
        if (parsed.incomplete && !eof)
            return;
        report (editor.apply (parsed), &player);
        input.clear();
    };
    prompt();
    for (;;) {
        for (auto& err : player.take_errors())
            std::cerr << "error: " << err << '\n';
        if (interrupted) {
            interrupted = 0;
            if (input.empty() && line.empty())
                player.abort();
            input.clear();
            line.clear();
            if (terminal.interactive)
                std::cout << "^C\n";
            prompt();
        }
        pollfd fd{ STDIN_FILENO, POLLIN, 0 };
        auto   ready = poll (&fd, 1, 50);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }
        if (!ready)
            continue;
        char data[1024];
        auto count = read (STDIN_FILENO, data, sizeof (data));
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }
        if (!count) {
            if (!input.empty() || !line.empty())
                submit (true);
            break;
        }
        for (ssize_t i = 0; i < count; ++i) {
            auto c = data[i];
            if (c == '\n') {
                if (terminal.interactive)
                    std::cout << '\n';
                submit();
                prompt();
                continue;
            }
            if (terminal.interactive && c == 4) {
                if (!input.empty() || !line.empty())
                    submit (true);
                return 0;
            }
            if (terminal.interactive && (c == 127 || c == '\b')) {
                if (!line.empty()) {
                    size_t j = line.size() - 1;
                    while (j && (static_cast<unsigned char> (line[j]) & 0xc0) == 0x80)
                        --j;
                    line.resize (j);
                    std::cout << "\b \b" << std::flush;
                }
                continue;
            }
            line += c;
            if (terminal.interactive)
                std::cout.put (c).flush();
        }
    }
}
