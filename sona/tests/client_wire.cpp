#include <gtest/gtest.h>
#include <filesystem>
#include <thread>
#include "bitvm/proto/catalog.hpp"
#include "bitvm/proto/codec.hpp"
#include "sona/client.hpp"

namespace
{
using namespace sona;
using namespace bitvm::proto;
class Wire {
public:
    explicit Wire (Fd fd) : fd_ (std::move (fd)) {}
    Message
    read () {
        std::vector<std::byte> bytes;
        reader_.receive (fd_.get(), bytes).value();
        return decode (bytes).value();
    }
    void
    send (Message msg) {
        send_message (fd_.get(), encode (msg).value()).value();
    }
    Welcome
    welcome () {
        Welcome w;
        w.client_id    = 255;
        w.id_base      = 0xff000000;
        w.catalog_hash = catalog_hash();
        w.max_message  = 64;
        w.sample_rate  = 48000;
        w.block_size   = 64;
        return w;
    }

private:
    Fd            fd_;
    MessageReader reader_;
};

class ClientWire : public ::testing::Test {
protected:
    void
    SetUp () override {
        char dir[] = "/tmp/sona-wire-XXXXXX";
        ASSERT_TRUE (mkdtemp (dir));
        dir_ = dir;
        if (auto old = getenv ("XDG_RUNTIME_DIR")) {
            previous_ = old;
        }
        ASSERT_EQ (setenv ("XDG_RUNTIME_DIR", dir, 1), 0);
        auto listener = proto::listen (socket_path().value(), 1, false);
        ASSERT_TRUE (listener) << listener.error().detail;
        listener_ = std::move (*listener);
    }
    void
    TearDown () override {
        if (thread_.joinable()) {
            thread_.join();
        }
        if (previous_) {
            setenv ("XDG_RUNTIME_DIR", previous_->c_str(), 1);
        } else {
            unsetenv ("XDG_RUNTIME_DIR");
        }
        std::filesystem::remove_all (dir_);
    }
    template <class F>
    auto
    connect (F serve) {
        thread_ = std::thread ([this, serve] {
            Wire w (proto::accept (listener_, false).value());
            auto hello = w.read();
            EXPECT_EQ (std::get<Hello> (hello.body).events, kEventMask);
            serve (w, hello.seq);
        });
        ConnectionOptions options;
        options.autostart = false;
        return Client::connect (options);
    }

private:
    Fd                         listener_;
    std::thread                thread_;
    std::string                dir_;
    std::optional<std::string> previous_;
};

TEST_F (ClientWire, RejectsDifferentCatalog) {
    auto c = connect ([] (Wire& w, auto seq) {
        auto info = w.welcome();
        info.catalog_hash ^= 1;
        w.send ({ seq, info });
    });
    EXPECT_FALSE (c);
}
TEST_F (ClientWire, RejectReasonReachesCaller) {
    auto c = connect ([] (Wire& w, auto seq) {
        w.send ({ seq, Reject{ ErrorCode::limit, "no client numbers" } });
    });
    ASSERT_FALSE (c);
    EXPECT_EQ (c.error(), "no client numbers");
}
TEST_F (ClientWire, OutOfOrderRepliesAndEventsHaveIndependentSequenceSpaces) {
    auto c =
        connect ([] (Wire& w, auto seq) {
            w.send ({ seq, w.welcome() });
            auto load   = w.read().seq;
            auto status = w.read().seq;
            w.send ({ status, Reply{ static_cast<std::uint16_t> (Opcode::status), StatusInfo{} } });
            w.send ({ load, Event{ Xrun{ 3 } } });
            w.send (
                { load,
                  Reply{ static_cast<std::uint16_t> (Opcode::buf_load),
                         BufLoaded{ 5, 64, 1, 48000 } } }
            );
        }).value();
    auto load   = c->request (BufLoad{ "sound.wav", 0, 0 }).value();
    auto status = c->request (Status{}).value();
    EXPECT_EQ (std::get<BufLoaded> (c->wait (load).value()).buf, 5U);
    EXPECT_TRUE (std::holds_alternative<StatusInfo> (c->wait (status).value()));
    auto events = c->take_events();
    ASSERT_EQ (events.size(), 1U);
    EXPECT_EQ (events[0].missed, 1U);
    EXPECT_EQ (std::get<Xrun> (events[0].data).count, 3U);
}
TEST_F (ClientWire, RejectsReplyWithWrongOpcode) {
    auto c =
        connect ([] (Wire& w, auto seq) {
            w.send ({ seq, w.welcome() });
            w.send ({ w.read().seq, Reply{ static_cast<std::uint16_t> (Opcode::sync), Empty{} } });
        }).value();
    EXPECT_FALSE (c->call (Status{}));
    EXPECT_FALSE (c->connected());
}
TEST_F (ClientWire, SplitBundlesKeepTimestampOrderAndErrorCorrelation) {
    auto   c = connect ([] (Wire& w, auto seq) {
                 w.send ({ seq, w.welcome() });
                 unsigned      commands = 0;
                 std::uint32_t last     = 0;
                 while (commands < 12) {
                     auto        m = w.read();
                     const auto& b = std::get<Bundle> (m.body);
                     EXPECT_EQ (b.time, 123456);
                     for (auto& cmd : b.commands) {
                         EXPECT_EQ (std::get<NodeRun> (cmd).id, ++commands);
                     }
                     last = m.seq;
                 }
                 w.send (
                     { 1,
                       Event{ ErrorEvent{ last,
                                          0,
                                          static_cast<std::uint16_t> (Opcode::node_run),
                                          ErrorCode::limit,
                                          1,
                                          "full" } } }
                 );
                 auto q = w.read();
                 w.send ({ q.seq, Reply{ static_cast<std::uint16_t> (Opcode::sync), Empty{} } });
               }).value();
    Bundle b{ 123456, {} };
    for (unsigned i = 1; i <= 12; ++i) {
        b.commands.push_back (NodeRun{ i, true });
    }
    auto receipts = c->send (b).value();
    ASSERT_GT (receipts.size(), 1U);
    ASSERT_TRUE (c->call (Sync{}));
    auto events = c->take_events();
    ASSERT_EQ (events.size(), 1U);
    EXPECT_EQ (std::get<ErrorEvent> (events[0].data).bundle_seq, receipts.back());
}
}  // namespace
