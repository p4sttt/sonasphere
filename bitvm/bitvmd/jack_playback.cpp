#include "jack_playback.hpp"

#include <jack/jack.h>
#include <algorithm>
#include <iostream>

namespace bitvm
{
namespace
{
using Client = std::unique_ptr<jack_client_t, decltype (&jack_client_close)>;
enum class Failure {
    none,
    shutdown,
    sample_rate,
    port
};
static_assert (std::atomic<Failure>::is_always_lock_free);
static_assert (std::atomic<std::uint64_t>::is_always_lock_free);
static_assert (std::atomic<std::int64_t>::is_always_lock_free);
static_assert (std::atomic<float>::is_always_lock_free);

class JackPlayback final : public PlaybackStatus {
public:
    JackPlayback (Engine& engine, Client client) :
        PlaybackStatus (engine.config()),
        engine_ (engine),
        ports_ (engine.config().out_channels),
        scratch_ (ports_.size() * engine.config().block_size),
        handle_ (client.get()),
        client_ (std::move (client)) {}

    void
    start () {
        auto* c = client_.get();
        for (std::size_t i = 0; i < ports_.size(); ++i) {
            auto name = "out_" + std::to_string (i + 1);
            ports_[i].port =
                jack_port_register (c, name.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
            if (!ports_[i].port) {
                throw std::runtime_error ("cannot register JACK output " + name);
            }
        }
        jack_on_shutdown (c, shutdown, this);
        if (jack_set_process_callback (c, process, this) ||
            jack_set_xrun_callback (c, xrun, this) ||
            jack_set_sample_rate_callback (c, sample_rate, this) ||
            jack_set_latency_callback (c, latency_changed, this)) {
            throw std::runtime_error ("cannot register JACK callbacks");
        }
        engine_.start_live (monotonic_ns());
        if (jack_activate (c)) {
            throw std::runtime_error ("cannot activate JACK client");
        }
        for (const auto& output : ports_) {
            std::cerr << "bitvmd: JACK output " << jack_port_name (output.port) << '\n';
        }
    }

    bool
    failed () const noexcept override {
        return failure_.load() != Failure::none;
    }

    void
    stop () {
        const int status = jack_client_close (client_.release());
        switch (failure_.load()) {
            case Failure::shutdown:
                throw std::runtime_error ("JACK server disconnected");
            case Failure::sample_rate:
                throw std::runtime_error ("JACK sample rate changed; restart bitvmd");
            case Failure::port:
                throw std::runtime_error ("JACK output buffer unavailable");
            case Failure::none:
                break;
        }
        if (status != 0) {
            throw std::runtime_error ("cannot close JACK client");
        }
    }

private:
    static void
    shutdown (void* arg) noexcept {
        static_cast<JackPlayback*> (arg)->failure_.store (Failure::shutdown);
    }
    static int
    sample_rate (jack_nframes_t rate, void* arg) noexcept {
        auto& self = *static_cast<JackPlayback*> (arg);
        if (rate != self.engine_.config().sample_rate) {
            self.failure_.store (Failure::sample_rate);
        }
        return 0;
    }
    static int
    xrun (void* arg) noexcept {
        static_cast<JackPlayback*> (arg)->xruns_.fetch_add (1, std::memory_order_relaxed);
        return 0;
    }
    static void
    latency_changed (jack_latency_callback_mode_t mode, void* arg) noexcept {
        if (mode == JackPlaybackLatency) {
            auto&          self   = *static_cast<JackPlayback*> (arg);
            jack_nframes_t frames = 0;
            for (const auto& output : self.ports_) {
                jack_latency_range_t range{};
                jack_port_get_latency_range (output.port, mode, &range);
                frames = std::max (frames, range.max);
            }
            self.latency_.store (self.frame_ns (frames));
        }
    }
    std::int64_t
    frame_ns (jack_nframes_t frames) const noexcept {
        return static_cast<std::int64_t> (frames) * 1000000000 / engine_.config().sample_rate;
    }
    static int
    process (jack_nframes_t frames, void* arg) noexcept {
        return static_cast<JackPlayback*> (arg)->render (frames);
    }
    int
    render (jack_nframes_t frames) noexcept {
        const auto begin = monotonic_ns();
        for (auto& output : ports_) {
            output.buffer = static_cast<float*> (jack_port_get_buffer (output.port, frames));
            if (!output.buffer) {
                failure_.store (Failure::port);
            }
        }
        if (failed()) {
            for (auto& output : ports_) {
                if (output.buffer) {
                    std::fill_n (output.buffer, frames, 0.F);
                }
            }
            return 0;
        }
        const auto elapsed = jack_frames_since_cycle_start (handle_);
        const auto count   = xruns();
        engine_.observe_presentation (
            begin - frame_ns (elapsed) + latency(),
            count != previous_xruns_
        );
        previous_xruns_     = count;
        const auto channels = ports_.size();
        for (jack_nframes_t offset = 0; offset < frames;) {
            const auto chunk =
                std::min<jack_nframes_t> (frames - offset, engine_.config().block_size);
            engine_.process (std::span (scratch_).first (chunk * channels), chunk);
            for (std::size_t ch = 0; ch < channels; ++ch) {
                for (jack_nframes_t i = 0; i < chunk; ++i) {
                    ports_[ch].buffer[offset + i] = scratch_[i * channels + ch];
                }
            }
            offset += chunk;
        }
        record_load (frames, monotonic_ns() - begin);
        return 0;
    }

    struct Output {
        jack_port_t* port   = nullptr;
        float*       buffer = nullptr;
    };
    Engine&              engine_;
    std::vector<Output>  ports_;
    std::vector<float>   scratch_;
    std::atomic<Failure> failure_{ Failure::none };
    std::uint64_t        previous_xruns_ = 0;
    // closing waits for callbacks, so the client must be destroyed first.
    jack_client_t* const handle_;
    Client               client_;
};
}  // namespace

void
serve_jack (
    const proto::Fd&                  listener,
    EngineConfig                      config,
    const std::string&                name,
    bool                              cleanup,
    bool                              trace,
    const volatile std::sig_atomic_t& stopping
) {
    const auto    client_name = name.empty() ? "bitvmd" : "bitvmd-" + name;
    jack_status_t status{};
    Client        client (
        jack_client_open (client_name.c_str(), JackNoStartServer, &status),
        jack_client_close
    );
    if (!client) {
        throw std::runtime_error (
            "cannot open JACK client " + client_name + " (status " + std::to_string (status) + ")"
        );
    }
    config.sample_rate = jack_get_sample_rate (client.get());
    Engine       engine (config);
    JackPlayback playback (engine, std::move (client));
    playback.start();
    serve (listener, engine, playback, cleanup, trace, stopping);
    playback.stop();
}
}  // namespace bitvm
