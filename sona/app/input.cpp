#include "input.hpp"
#include <langinfo.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <clocale>
#include <cwchar>
#include <iostream>
#include <stdexcept>

namespace sona
{
volatile std::sig_atomic_t interrupted = 0;
namespace
{
volatile std::sig_atomic_t terminating = 0;
volatile std::sig_atomic_t resized     = 0;
void
signal_input (int signal) {
    if (signal == SIGWINCH)
        resized = 1;
    else
        terminating = 1;
}
}  // namespace

void
install_repl_signals () {
    struct sigaction action{};
    action.sa_handler = signal_input;
    sigemptyset (&action.sa_mask);
    for (int signal : { SIGHUP, SIGTERM, SIGQUIT, SIGWINCH })
        sigaction (signal, &action, nullptr);
}

ReplInput::ReplInput (lang::Player& player) : player_ (player) {
    if (!isatty (STDIN_FILENO) || (!isatty (STDOUT_FILENO) && !isatty (STDERR_FILENO)))
        return;
    if (!isatty (STDOUT_FILENO))
        display_ = stderr;
    // libedit converts between its wide edit buffer and the utf-8 source text.
    std::setlocale (LC_CTYPE, "");
    if (std::string_view (nl_langinfo (CODESET)) != "UTF-8" &&
        !std::setlocale (LC_CTYPE, "en_US.UTF-8") && !std::setlocale (LC_CTYPE, "C.UTF-8"))
        throw std::runtime_error ("cannot initialize a UTF-8 terminal locale");
    edit_    = el_init ("sona", stdin, display_, stderr);
    history_ = history_init();
    HistEvent entry{};
    if (!edit_ || !history_ || history (history_, &entry, H_SETSIZE, 256) < 0 ||
        el_set (edit_, EL_CLIENTDATA, this) < 0 || el_set (edit_, EL_EDITOR, "emacs") < 0 ||
        el_set (edit_, EL_PROMPT, prompt) < 0 || el_set (edit_, EL_HIST, history, history_) < 0 ||
        el_wset (edit_, EL_GETCFN, read_character) < 0 ||
        el_set (edit_, EL_BIND, "^[[3~", "ed-delete-next-char", nullptr) < 0 ||
        el_set (edit_, EL_BIND, "^[[H", "ed-move-to-beg", nullptr) < 0 ||
        el_set (edit_, EL_BIND, "^[[F", "ed-move-to-end", nullptr) < 0) {
        if (edit_)
            el_end (edit_);
        if (history_)
            history_end (history_);
        throw std::runtime_error ("cannot initialize the terminal editor");
    }
}

ReplInput::~ReplInput () {
    if (edit_)
        el_end (edit_);
    if (history_)
        history_end (history_);
}

ReplInput&
ReplInput::from (EditLine* edit) {
    void* data = nullptr;
    el_get (edit, EL_CLIENTDATA, &data);
    return *static_cast<ReplInput*> (data);
}

const char*
ReplInput::prompt (EditLine* edit) {
    return from (edit).continuation_ ? "....> " : "sona> ";
}

void
ReplInput::show_errors () {
    auto errors = player_.take_errors();
    if (errors.empty())
        return;
    bool redraw = edit_ && isatty (STDERR_FILENO);
    if (redraw) {
        std::fputs ("\r\033[J\n", display_);
        std::fflush (display_);
    }
    for (const auto& error : errors)
        std::cerr << "error: " << error << '\n';
    if (redraw)
        el_set (edit_, EL_REFRESH);
}

ssize_t
ReplInput::read_bytes (char* bytes, size_t size) {
    for (;;) {
        if (terminating) {
            event_ = InputEvent::terminate;
            return 0;
        }
        if (interrupted) {
            interrupted = 0;
            event_      = InputEvent::cancel;
            return 0;
        }
        if (resized && edit_) {
            resized = 0;
            el_resize (edit_);
            el_set (edit_, EL_REFRESH);
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= next_message_check_) {
            show_errors();
            next_message_check_ = now + std::chrono::milliseconds (50);
        }
        pollfd fd{ STDIN_FILENO, POLLIN, 0 };
        int    ready = poll (&fd, 1, 50);
        if (!ready)
            continue;
        auto count = ready < 0 ? -1 : read (STDIN_FILENO, bytes, size);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            event_ = count ? InputEvent::error : InputEvent::eof;
        return count;
    }
}

int
ReplInput::read_character (EditLine* edit, wchar_t* character) {
    auto& self = from (edit);
    if (self.event_ != InputEvent::line)
        return 0;
    std::mbstate_t state{};
    char           byte;
    while (self.read_bytes (&byte, 1) == 1) {
        if (byte == 3 || byte == 4) {
            self.event_ = byte == 3 ? InputEvent::cancel : InputEvent::eof;
            break;
        }
        auto result = std::mbrtowc (character, &byte, 1, &state);
        if (result == size_t (-2))
            continue;
        if (result == size_t (-1)) {
            state = {};
            el_beep (edit);
            continue;
        }
        return 1;
    }
    // libedit versions differ in what el_gets returns after eof with a partial line.
    auto* line = el_line (edit);
    self.buffered_.assign (line->buffer, line->lastchar);
    return 0;
}

InputLine
ReplInput::read_line (bool continuation) {
    continuation_ = continuation;
    event_        = InputEvent::line;
    if (edit_) {
        // enable terminal editing before the prompt can invite input.
        if (el_set (edit_, EL_PREP_TERM, 1) < 0)
            return { InputEvent::error, {} };
        int         count = 0;
        const char* line  = el_gets (edit_, &count);
        if (event_ != InputEvent::line) {
            if (event_ == InputEvent::cancel)
                std::fputs ("^C\n", display_);
            else
                std::fputc ('\n', display_);
            return { event_, std::exchange (buffered_, {}) };
        }
        if (!line)
            return { count < 0 ? InputEvent::error : InputEvent::eof, {} };
        std::string text (line, count);
        if (text.ends_with ('\n'))
            text.pop_back();
        return { InputEvent::line, std::move (text) };
    }
    for (;;) {
        auto end = buffered_.find ('\n');
        if (end != buffered_.npos) {
            auto line = buffered_.substr (0, end);
            buffered_.erase (0, end + 1);
            return { InputEvent::line, std::move (line) };
        }
        char bytes[4096];
        auto count = read_bytes (bytes, sizeof (bytes));
        if (count <= 0)
            return { event_, std::exchange (buffered_, {}) };
        buffered_.append (bytes, count);
    }
}

void
ReplInput::remember (const std::string& command) {
    if (history_ && command.find_first_not_of (" \t\r\n") != command.npos) {
        HistEvent entry{};
        history (history_, &entry, H_ENTER, command.c_str());
    }
}
}  // namespace sona
