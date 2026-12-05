#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include "live_fixture.hpp"

namespace
{
using namespace sona;
using namespace std::chrono_literals;
using test::LiveSession;

class ReplTerminal {
public:
    void
    start (bool controlling = true) {
        master_ = posix_openpt (O_RDWR | O_NOCTTY);
        ASSERT_GE (master_, 0);
        ASSERT_EQ (fcntl (master_, F_SETFL, O_NONBLOCK), 0);
        ASSERT_EQ (grantpt (master_), 0);
        ASSERT_EQ (unlockpt (master_), 0);
        slave_ = open (ptsname (master_), O_RDWR | O_NOCTTY);
        ASSERT_GE (slave_, 0);
        winsize window{ 24, 48, 0, 0 };
        ASSERT_EQ (ioctl (slave_, TIOCSWINSZ, &window), 0);
        ASSERT_EQ (tcgetattr (slave_, &original_), 0);
        pid_ = fork();
        ASSERT_GE (pid_, 0);
        if (!pid_) {
            if (controlling && (setsid() < 0 || ioctl (slave_, TIOCSCTTY, 0) < 0))
                _exit (126);
            for (int fd : { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
                if (dup2 (slave_, fd) < 0)
                    _exit (126);
            close (master_);
            close (slave_);
            setenv ("TERM", "xterm-256color", 1);
            setenv ("LC_ALL", "C", 1);
            setenv ("PATH", "/nonexistent", 1);
            execl (getenv ("SONA_TEST_CLI"), "sona", "--name", "music", nullptr);
            _exit (127);
        }
        ASSERT_TRUE (expect ("sona> "));
    }
    ~ReplTerminal () {
        if (master_ >= 0)
            close (master_);
        if (slave_ >= 0)
            close (slave_);
        if (pid_ > 0) {
            kill (pid_, SIGKILL);
            waitpid (pid_, nullptr, 0);
        }
    }
    void
    send (std::string_view keys) {
        ASSERT_EQ (write (master_, keys.data(), keys.size()), static_cast<ssize_t> (keys.size()));
    }
    ::testing::AssertionResult
    expect (std::string_view text) {
        auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            auto pos = output_.find (text);
            if (pos != output_.npos) {
                if (output_.substr (0, pos).find ("error:") != std::string::npos &&
                    text == "sona> ")
                    return ::testing::AssertionFailure() << output_;
                output_.erase (0, pos + text.size());
                return ::testing::AssertionSuccess();
            }
            pollfd fd{ master_, POLLIN, 0 };
            if (poll (&fd, 1, 100) <= 0)
                continue;
            char data[4096];
            auto count = read (master_, data, sizeof (data));
            if (count <= 0)
                break;
            output_.append (data, count);
        }
        return ::testing::AssertionFailure() << "waiting for " << text << " in " << output_;
    }
    void
    finish () {
        int status;
        for (int i = 0; i < 500; ++i) {
            char data[4096];
            while (read (master_, data, sizeof (data)) > 0) {}
            if (waitpid (pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                ASSERT_TRUE (WIFEXITED (status));
                EXPECT_EQ (WEXITSTATUS (status), 0);
                return;
            }
            std::this_thread::sleep_for (10ms);
        }
        FAIL() << "sona did not exit";
    }
    void
    expect_restored () const {
        termios after{};
        ASSERT_EQ (tcgetattr (slave_, &after), 0);
        EXPECT_EQ (after.c_lflag, original_.c_lflag);
        EXPECT_EQ (after.c_iflag, original_.c_iflag);
        EXPECT_EQ (after.c_oflag, original_.c_oflag);
        EXPECT_EQ (after.c_cflag, original_.c_cflag);
        EXPECT_TRUE (std::ranges::equal (after.c_cc, original_.c_cc));
    }
    void
    terminate () const {
        ASSERT_EQ (kill (pid_, SIGTERM), 0);
    }

private:
    int         master_ = -1, slave_ = -1;
    pid_t       pid_ = -1;
    termios     original_{};
    std::string output_;
};

TEST (ReplInput, EditsUtf8AndRecallsMultilineEntriesWithoutLosingTheDraft) {
    ReplTerminal tty;
    ASSERT_NO_FATAL_FAILURE (tty.start());
    tty.send (":зв界Xк\033[D\177\033[D\033[3~у\n");
    ASSERT_TRUE (tty.expect ("unknown command ':звук'"));
    ASSERT_TRUE (tty.expect ("sona> "));
    tty.send ("p = [\n");
    ASSERT_TRUE (tty.expect ("....> "));
    tty.send ("unknown\n]\n");
    ASSERT_TRUE (tty.expect ("unknown name 'unknown'"));
    ASSERT_TRUE (tty.expect ("sona> "));
    tty.send (":draft\033[A\033[B\n");
    ASSERT_TRUE (tty.expect ("unknown command ':draft'"));
    ASSERT_TRUE (tty.expect ("sona> "));
    tty.send ("\033[A\033[A\005\033[D\033[D2\n");
    ASSERT_TRUE (tty.expect ("unknown name 'unknown2'"));
    ASSERT_TRUE (tty.expect ("<repl>:2:1"));
    ASSERT_TRUE (tty.expect ("sona> "));
    tty.send ("\004");
    tty.finish();
}

TEST (ReplInput, FlushesPartialInputAtEofAndRestoresTerminalOnExit) {
    // keep the slave open outside a controlling session to inspect it after exit on macos.
    ReplTerminal tty;
    ASSERT_NO_FATAL_FAILURE (tty.start (false));
    tty.send (":конец\033[D\004");
    ASSERT_TRUE (tty.expect ("unknown command ':конец'"));
    ASSERT_NO_FATAL_FAILURE (tty.finish());
    tty.expect_restored();
    ReplTerminal next;
    ASSERT_NO_FATAL_FAILURE (next.start (false));
    next.send ("partial");
    ASSERT_TRUE (next.expect ("partial"));
    next.terminate();
    ASSERT_NO_FATAL_FAILURE (next.finish());
    next.expect_restored();
}

TEST_F (LiveSession, EditingAndIdleInterruptsDuringPlayback) {
    auto monitor = Client::connect (options_);
    ASSERT_TRUE (monitor);
    auto has_voice = [&] (bool expected) {
        for (int i = 0; i < 100; ++i) {
            auto tree = (*monitor)->call (proto::Tree{});
            if (!tree)
                return false;
            const auto& entries = std::get<proto::TreeInfo> (*tree).entries;
            bool        voice   = std::ranges::any_of (entries, [] (const auto& e) {
                return e.kind == proto::NodeKind::synth;
            });
            if (voice == expected)
                return true;
            std::this_thread::sleep_for (25ms);
        }
        return false;
    };
    ReplTerminal tty;
    ASSERT_NO_FATAL_FAILURE (tty.start());
    tty.send ("inst dc() {ret _voice { signal = 0.01 }}\np = [dc]\nplay p\n");
    ASSERT_TRUE (tty.expect ("sona> "));
    ASSERT_TRUE (tty.expect ("sona> "));
    ASSERT_TRUE (tty.expect ("sona> "));
    ASSERT_TRUE (has_voice (true));
    tty.send ("partial = [\n");
    ASSERT_TRUE (tty.expect ("....> "));
    tty.send ("\003");
    ASSERT_TRUE (tty.expect ("sona> "));
    EXPECT_TRUE (has_voice (true));
    tty.send ("\003");
    ASSERT_TRUE (tty.expect ("sona> "));
    EXPECT_TRUE (has_voice (false));
    tty.send ("play p\n");
    ASSERT_TRUE (tty.expect ("sona> "));
    ASSERT_TRUE (has_voice (true));
    tty.send (":mesage\033[D\033[D\033[D");
    ASSERT_TRUE (tty.expect (":mesage"));
    stop();
    ASSERT_TRUE (tty.expect ("error: start bitvmd"));
    ASSERT_TRUE (tty.expect ("sona> :mesage"));
    tty.send ("s\n");
    ASSERT_TRUE (tty.expect ("unknown command ':message'"));
    tty.send ("\004");
    tty.finish();
}
}  // namespace
