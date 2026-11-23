#pragma once
#include "sona/language.hpp"
#include "sona/midi.hpp"

namespace sona::lang
{
struct Snapshot {
    std::vector<Node>                  statements;
    std::shared_ptr<const Composition> composition;
    std::vector<ResourceUse>           resources;
};
class Player {
public:
    explicit Player (ConnectionOptions options = {}, std::unique_ptr<MidiOutput> midi = {});
    ~Player ();
    Player (const Player&)                                    = delete;
    Player&                         operator= (const Player&) = delete;
    Result<void>                    publish (std::shared_ptr<const Snapshot> snapshot);
    Result<void>                    stop ();
    Result<void>                    abort ();
    bool                            busy () const;
    bool                            playing () const;
    std::shared_ptr<const Snapshot> sounding () const;
    std::vector<std::string>        take_errors ();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class Editor {
public:
    explicit Editor (Player& player) : player_ (player) {}
    std::vector<Diagnostic> apply (const Program& program, bool replace_all = false);
    const std::vector<Node>&
    definitions () const {
        return definitions_;
    }

private:
    Player&           player_;
    std::vector<Node> definitions_;
};
}  // namespace sona::lang
