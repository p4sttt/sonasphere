#include <poll.h>
#include <termios.h>
#include <unistd.h>
#include <cerrno>
#include <csignal>
#include <iostream>
#include "sona/live.hpp"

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
}  // namespace
int
main (int argc, char** argv) {
    sona::ConnectionOptions options;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--name" && i + 1 < argc)
            options.name = argv[++i];
        else if (arg == "--help") {
            std::cout << "usage: sona [--name SERVER]\ninteractive commands: play, :stop, :abort\n";
            return 0;
        } else {
            std::cerr << "error: unexpected argument '" << arg << "'\n";
            return 2;
        }
    }
    sona::lang::Player player (options);
    sona::lang::Editor editor (player);
    Terminal           terminal;
    struct sigaction   action{};
    action.sa_handler = interrupt;
    sigemptyset (&action.sa_mask);
    sigaction (SIGINT, &action, nullptr);
    std::string input, line;
    auto        prompt = [&] {
        if (terminal.interactive)
            std::cout << (input.empty() ? "sona> " : "....> ") << std::flush;
    };
    auto submit = [&] (bool eof = false) {
        if (input.empty() && line.starts_with (':')) {
            auto cmd = line.substr (0, line.find_last_not_of (" \t\r") + 1);
            if (cmd == ":stop")
                player.stop();
            else if (cmd == ":abort")
                player.abort();
            else
                std::cerr << "error: unknown command '" << cmd << "'\n";
            line.clear();
            return;
        }
        input += line;
        input += '\n';
        line.clear();
        auto parsed = sona::lang::parse ({ "<repl>", input });
        if (parsed.incomplete && !eof)
            return;
        auto errors = editor.apply (parsed);
        for (auto& d : errors)
            std::cerr << d.format() << '\n';
        if (!errors.empty() && player.playing())
            std::cerr << "Previous version is still playing.\n";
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
