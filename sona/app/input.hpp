#pragma once
#include <histedit.h>
#include <chrono>
#include <csignal>
#include <string>
#include "sona/live.hpp"

namespace sona
{
enum class InputEvent {
    line,
    cancel,
    eof,
    terminate,
    error
};
struct InputLine {
    InputEvent  event;
    std::string text;
};

class ReplInput {
public:
    explicit ReplInput (lang::Player& player);
    ~ReplInput ();
    ReplInput (const ReplInput&)            = delete;
    ReplInput& operator= (const ReplInput&) = delete;
    InputLine  read_line (bool continuation);
    void       remember (const std::string& command);

private:
    static ReplInput&                     from (EditLine* edit);
    static const char*                    prompt (EditLine* edit);
    static int                            read_character (EditLine* edit, wchar_t* character);
    ssize_t                               read_bytes (char* bytes, size_t size);
    void                                  show_errors ();
    lang::Player&                         player_;
    History*                              history_      = nullptr;
    EditLine*                             edit_         = nullptr;
    FILE*                                 display_      = stdout;
    bool                                  continuation_ = false;
    InputEvent                            event_        = InputEvent::line;
    std::string                           buffered_;
    std::chrono::steady_clock::time_point next_message_check_{};
};

extern volatile std::sig_atomic_t interrupted;
void                              install_repl_signals ();
}  // namespace sona
