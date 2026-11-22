#pragma once

#include <map>
#include <memory>
#include <set>
#include "bitvm/proto/messages.hpp"
#include "bitvm/proto/transport.hpp"

namespace sona
{
namespace proto = bitvm::proto;
template <class T>
using Result = std::expected<T, std::string>;

struct ConnectionOptions {
    std::string  name;
    bool         autostart        = true;
    std::string  executable       = "bitvmd";
    std::uint8_t requested_client = 0;
};

struct Notification {
    std::uint32_t    sequence;
    std::uint32_t    missed;
    proto::EventData data;
};

// single control-thread owner. requests and events may interleave on the wire.
class Client {
public:
    static Result<std::unique_ptr<Client>> connect (const ConnectionOptions& options);
    const proto::Welcome&
    welcome () const {
        return welcome_;
    }
    bool
    connected () const {
        return fd_.valid();
    }
    Result<std::uint32_t>     request (proto::CallCommand command);
    Result<proto::CallResult> wait (std::uint32_t sequence);
    Result<proto::CallResult> call (proto::CallCommand command);
    Result<void>              poll_events ();
    std::vector<Notification> take_events ();
    Result<proto::NodeId>     reserve_node ();
    bool
    active (proto::NodeId id) const {
        return active_.contains (id);
    }
    void
    retain_id (proto::NodeId id) {
        retained_.insert (id);
    }
    void                               cancel_reservation (proto::NodeId id);
    Result<std::vector<std::uint32_t>> send (const proto::Bundle& bundle);

private:
    friend class Session;
    pid_t server_pid_    = 0;
    dev_t socket_device_ = 0;
    ino_t socket_inode_  = 0;
    explicit Client (proto::Fd fd) : fd_ (std::move (fd)) {}
    Result<std::uint32_t>                 write (proto::MessageBody body);
    Result<std::optional<proto::Message>> read (bool wait);
    Result<bool>                          dispatch (bool wait);
    proto::Fd                             fd_;
    proto::MessageReader                  reader_;
    proto::Welcome                        welcome_;
    struct Pending {
        proto::Opcode               opcode;
        std::optional<proto::Reply> reply;
    };
    std::map<std::uint32_t, Pending> pending_;
    std::vector<Notification>        events_;
    std::uint64_t                    sequence_       = 1;
    std::uint32_t                    event_sequence_ = 0;
    std::uint32_t                    offset_         = 0;
    std::set<proto::NodeId>          reserved_, active_, retained_;
    std::vector<proto::NodeId>       available_;
};
}  // namespace sona
