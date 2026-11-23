#include "monitor.hpp"
#include "ctl_wire.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <system_error>

namespace bitvm::ctl
{
namespace
{
using namespace proto;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

volatile sig_atomic_t stopping = 0;
void
stop (int) {
    stopping = 1;
}

class Terminal {
public:
    Terminal () {
        if (!isatty (STDIN_FILENO) || !isatty (STDOUT_FILENO)) {
            throw std::runtime_error ("monitor requires a terminal on stdin and stdout");
        }
        if (tcgetattr (STDIN_FILENO, &saved_) < 0) {
            throw std::system_error (errno, std::generic_category(), "read terminal settings");
        }
        auto mode = saved_;
        mode.c_lflag &= ~(ICANON | ECHO | ECHONL);
        mode.c_iflag &= ~IXON;
        mode.c_cc[VMIN]  = 1;
        mode.c_cc[VTIME] = 0;
        if (tcsetattr (STDIN_FILENO, TCSANOW, &mode) < 0) {
            throw std::system_error (errno, std::generic_category(), "set terminal mode");
        }
        std::fputs ("\033[?1049h\033[?25l\033[2J", stdout);
        std::fflush (stdout);
    }
    ~Terminal () {
        while (tcsetattr (STDIN_FILENO, TCSANOW, &saved_) < 0 && errno == EINTR) {}
        std::fputs ("\033[?25h\033[?1049l", stdout);
        std::fflush (stdout);
    }
    Terminal (const Terminal&)            = delete;
    Terminal& operator= (const Terminal&) = delete;

private:
    termios saved_{};
};

struct Snapshot {
    std::optional<StatusInfo> status;
    TreeInfo                  tree;
    std::optional<Xrun>       last_xrun;
};

void
draw (std::string_view name, const Snapshot& snapshot, std::size_t& first, std::string& previous) {
    winsize size{};
    if (ioctl (STDOUT_FILENO, TIOCGWINSZ, &size) < 0) {
        throw std::system_error (errno, std::generic_category(), "read terminal size");
    }
    const int   rows = size.ws_row;
    const int   cols = size.ws_col;
    std::string frame;
    int         row  = 0;
    auto        line = [&] (std::string value) {
        if (row < rows) {
            frame += std::format ("\033[{};1H\033[K", ++row);
            frame.append (value, 0, cols);
        }
    };
    if (cols < 22 || rows < 9) {
        line ("q quit | resize");
        line ("minimum 22 x 9");
    } else {
        line (std::format ("bitvmd {} | monitor", name.empty() ? "default" : name));
        if (!snapshot.status) {
            line ("Waiting for snapshot...");
        } else {
            const auto& s = *snapshot.status;
            line (std::format ("DSP {:.1f}% peak {:.1f}%", s.cpu_avg * 100, s.cpu_peak * 100));
            line (std::format ("Late played {}", s.late_played));
            line (std::format ("Late dropped {}", s.late_dropped));
            std::string xruns = std::format ("Xruns {}", s.xruns);
            if (snapshot.last_xrun) {
                xruns += std::format ("  last event +{}", snapshot.last_xrun->count);
            }
            line (xruns);
            line (std::format ("Synths {}  Groups {}", s.nodes, s.groups));
            if (rows >= 13) {
                line (
                    std::format (
                        "RT queue {}/{}  Skipped {}",
                        s.rt_queue_used,
                        s.rt_queue_capacity,
                        s.skipped
                    )
                );
                line (std::format ("Event drops (here) {}", s.events_dropped));
            }
            const auto& entries = snapshot.tree.entries;
            const auto  visible = static_cast<std::size_t> (rows - row - 2);
            first = std::min (first, entries.size() - std::min (visible, entries.size()));
            line (
                std::format (
                    "{} {}/{}",
                    snapshot.tree.truncated ? "Tree (partial)" : "Tree",
                    entries.empty() ? 0 : first + 1,
                    entries.size()
                )
            );
            for (std::size_t i = first; i < entries.size() && i - first < visible; ++i) {
                const auto& entry = entries[i];
                std::string text  = std::format (
                    "{} {:08x} {}",
                    entry.kind == NodeKind::group ? "group" : "synth",
                    entry.id,
                    entry.running ? "run" : "pause"
                );
                if (entry.parent != kNoParent) {
                    text += std::format ("  parent {:08x}", entry.parent);
                }
                if (entry.kind == NodeKind::synth) {
                    text += std::format ("  def {}", entry.def);
                }
                line (text);
            }
        }
        line ("q quit  j/k scroll");
    }
    if (row < rows) {
        frame += std::format ("\033[{};1H\033[J", row + 1);
    }
    if (frame != previous) {
        std::fwrite (frame.data(), 1, frame.size(), stdout);
        std::fflush (stdout);
        previous = std::move (frame);
    }
}
}  // namespace

void
monitor (int socket, std::string_view name) {
    if (auto ok = proto::set_non_blocking (socket, true); !ok) {
        throw std::runtime_error (ok.error().detail);
    }
    // this subcommand owns the process until it exits.
    struct sigaction action{};
    sigemptyset (&action.sa_mask);
    action.sa_handler = stop;
    for (int sig : { SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP }) {
        if (sigaction (sig, &action, nullptr) < 0) {
            throw std::system_error (
                errno,
                std::generic_category(),
                "install monitor signal handler"
            );
        }
    }

    Terminal                     terminal;
    Snapshot                     snapshot;
    proto::StatusInfo            next_status;
    proto::MessageReader         reader;
    std::vector<std::byte>       bytes;
    std::size_t                  first = 0;
    std::string                  previous;
    std::uint32_t                seq       = 1;
    bool                         connected = false;
    std::optional<proto::Opcode> pending;
    auto                         deadline = Clock::now() + 5s;
    auto                         refresh  = Clock::now();
    send (socket, { seq, hello (0, proto::kEventXrun) });
    auto next_draw = Clock::now();
    while (!stopping) {
        const auto now = Clock::now();
        if ((!connected || pending) && now >= deadline) {
            throw std::runtime_error ("monitor timed out waiting for bitvmd");
        }
        if (connected && !pending && now >= refresh) {
            send (socket, { ++seq, proto::Call{ proto::Status{} } });
            pending  = proto::Opcode::status;
            deadline = now + 5s;
        }
        if (now >= next_draw) {
            draw (name, snapshot, first, previous);
            next_draw = now + 100ms;
        }
        pollfd fds[] = { { STDIN_FILENO, POLLIN, 0 }, { socket, POLLIN, 0 } };
        if (::poll (fds, 2, 100) < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::system_error (errno, std::generic_category(), "monitor poll");
        }
        if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            return;
        }
        if (fds[0].revents & POLLIN) {
            char       keys[32];
            const auto count = ::read (STDIN_FILENO, keys, sizeof (keys));
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return;
            }
            for (const auto key : std::string_view (keys, count)) {
                if (key == 'q' || key == 3 || key == 4) {
                    return;
                }
                if (key == 'j' && first < snapshot.tree.entries.size()) {
                    ++first;
                } else if (key == 'k' && first) {
                    --first;
                }
            }
        }
        if (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            throw std::runtime_error ("lost connection to bitvmd");
        }
        if (!(fds[1].revents & POLLIN)) {
            continue;
        }
        if (auto ok = reader.receive (socket, bytes); !ok) {
            if (ok.error().kind == proto::TransportErrc::would_block) {
                continue;
            }
            throw std::runtime_error ("lost connection to bitvmd: " + ok.error().detail);
        }
        auto msg = proto::decode (bytes);
        if (!msg) {
            throw std::runtime_error (std::string (msg.error().detail));
        }
        if (!connected) {
            welcome (*msg, seq);
            connected = true;
        } else if (auto* event = std::get_if<proto::Event> (&msg->body)) {
            if (auto* xrun = std::get_if<proto::Xrun> (&event->data)) {
                snapshot.last_xrun = *xrun;
            }
        } else {
            auto* reply = std::get_if<proto::Reply> (&msg->body);
            if (!reply || !pending || msg->seq != seq ||
                reply->opcode != static_cast<std::uint16_t> (*pending)) {
                throw std::runtime_error ("unexpected monitor reply");
            }
            if (auto* error = std::get_if<proto::CallError> (&reply->outcome)) {
                throw std::runtime_error (
                    std::format ("monitor request failed: {}", name_of (error->code))
                );
            }
            auto& result = std::get<proto::CallResult> (reply->outcome);
            if (*pending == proto::Opcode::status) {
                next_status = std::get<proto::StatusInfo> (result);
                send (socket, { ++seq, proto::Call{ proto::Tree{} } });
                pending  = proto::Opcode::tree;
                deadline = Clock::now() + 5s;
            } else {
                snapshot.status = next_status;
                snapshot.tree   = std::get<proto::TreeInfo> (std::move (result));
                pending.reset();
                refresh = Clock::now() + 500ms;
            }
        }
    }
}
}  // namespace bitvm::ctl
