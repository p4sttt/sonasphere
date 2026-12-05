#include <spawn.h>
#include <sys/wait.h>
#include <fstream>
#include <iomanip>
#include <sstream>
#include "bitvm/proto/text.hpp"
#include "sona/files.hpp"
#include "sona_paths.hpp"
#include "temp_file.hpp"
#ifdef __APPLE__
    #include <crt_externs.h>
#else
extern char** environ;
#endif

namespace sona::lang
{
namespace fs = std::filesystem;
namespace
{
Result<void>
write_score (const Composition& composition, Tick end, const fs::path& path) {
    std::ofstream out (path);
    uint32_t      sequence = 1;
    auto          write    = [&] (proto::MessageBody body) {
        out << proto::disassemble (proto::Message{ sequence++, std::move (body) }, {});
    };
    SceneHandles handles;
    auto&        scene = composition.scene;
    for (auto& def : scene.definitions) {
        auto encoded = proto::encode_graph (def);
        if (!encoded)
            return std::unexpected (encoded.error().message);
        write (proto::Call{ proto::DefLoad{ std::move (*encoded) } });
        handles.definitions_.push_back (handles.definitions_.size() + 1);
    }
    for (auto& buffer : scene.buffers) {
        std::visit (
            [&] (const auto& cmd) {
                write (proto::Call{ cmd });
            },
            buffer
        );
        handles.buffers_.push_back (handles.buffers_.size());
    }
    uint32_t audio = 2, control = 0;
    for (auto bus : scene.buses) {
        write (proto::Call{ bus });
        auto& base = bus.kind == proto::BusKind::audio ? audio : control;
        handles.buses_.push_back (base);
        base += bus.count;
    }
    proto::NodeId next = proto::kClientIdSize;
    for (auto parent : scene.parents) {
        if (parent && *parent >= handles.groups_.size())
            return std::unexpected ("group requires an earlier parent");
        write (
            proto::Bundle{
                0,
                { proto::GroupNew{ next,
                                   proto::AddAction::tail,
                                   parent ? handles.groups_[*parent] : proto::kRootGroup } } }
        );
        handles.groups_.push_back (next++);
    }
    auto voice = [&] (const Trigger& trigger, Tick time, bool effect) -> Result<void> {
        auto node = handles.voice (scene, trigger);
        if (!node)
            return std::unexpected (node.error());
        if (next >= 2 * proto::kClientIdSize)
            return std::unexpected ("offline node id range exhausted");
        node->id = next++;
        if (effect) {
            node->add = proto::AddAction::tail;
            handles.effects_.push_back (node->id);
        }
        write (proto::Bundle{ time, { std::move (*node) } });
        return {};
    };
    for (auto& effect : scene.effects)
        if (auto ok = voice (effect, 0, true); !ok)
            return ok;
    for (Tick begin = 0; begin < end;) {
        auto until  = std::min<Tick> (end, begin + 100000000);
        auto events = composition.events ({ begin, until });
        if (!events)
            return std::unexpected (events.error());
        for (auto& event : *events) {
            if (auto note = std::get_if<Trigger> (&event.event)) {
                if (auto ok = voice (*note, event.tick, false); !ok)
                    return ok;
            } else {
                auto change = handles.adjust (scene, std::get<Adjust> (event.event));
                if (!change)
                    return std::unexpected (change.error());
                write (proto::Bundle{ event.tick, { std::move (*change) } });
            }
        }
        begin = until;
    }
    out.close();
    if (!out)
        return std::unexpected ("cannot write offline score");
    return {};
}
}  // namespace
Result<void>
render (const Composition& composition, const fs::path& output) {
    auto end = composition.end();
    if (!end)
        return std::unexpected (
            "composition has no finite end; set 'dur' on the clip or an outer 'length'"
        );
    if (*end > 86400LL * 1000000000)
        return std::unexpected ("render duration exceeds 86400 seconds");
    try {
        TempFile score (fs::temp_directory_path(), ".bvs");
        if (auto ok = write_score (composition, *end, score.path()); !ok)
            return ok;
        TempFile wav (fs::absolute (output).parent_path());
        auto     directory = executable_directory();
        auto     renderer  = directory == SONA_BUILD_BIN ? fs::path (SONA_BUILD_RENDERER) :
                                                           directory / "bitvm-render";
        if (directory.empty() || !fs::exists (renderer))
            renderer = "bitvm-render";
        std::ostringstream duration;
        duration << *end / 1000000000 << '.' << std::setw (9) << std::setfill ('0')
                 << *end % 1000000000;
        std::vector<std::string> args{ renderer.string(),     "--duration",
                                       duration.str(),        "--",
                                       score.path().string(), wav.path().string() };
        std::vector<char*>       argv;
        for (auto& arg : args)
            argv.push_back (arg.data());
        argv.push_back (nullptr);
#ifdef __APPLE__
        auto env = *_NSGetEnviron();
#else
        auto env = environ;
#endif
        pid_t pid;
        if (auto code = posix_spawnp (&pid, argv.front(), nullptr, nullptr, argv.data(), env))
            return std::unexpected ("start bitvm-render: " + std::system_category().message (code));
        int status;
        while (waitpid (pid, &status, 0) < 0)
            if (errno != EINTR)
                return std::unexpected ("cannot wait for bitvm-render");
        if (!WIFEXITED (status) || WEXITSTATUS (status))
            return std::unexpected ("bitvm-render did not finish successfully");
        fs::rename (wav.path(), output);
        return {};
    } catch (const std::system_error& e) {
        return std::unexpected (e.what());
    }
}
}  // namespace sona::lang
