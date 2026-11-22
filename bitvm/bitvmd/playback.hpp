#pragma once

#include <atomic>

#include <semaphore>
#include <thread>
#include <vector>
#include "bitvm/audio_output.hpp"
#include "bitvm/engine.hpp"

namespace bitvm
{
std::int64_t monotonic_ns () noexcept;

class Playback {
public:
    Playback (Engine& engine, std::unique_ptr<AudioBackend> output, bool paced);
    ~Playback ();
    Playback (const Playback&)            = delete;
    Playback& operator= (const Playback&) = delete;
    void      stop ();
    void      update_status (proto::StatusInfo& info);
    std::int64_t
    latency () const noexcept {
        return latency_.load();
    }
    std::uint64_t
    xruns () const noexcept {
        return xruns_.load();
    }
    bool
    failed () const noexcept {
        return failed_.load();
    }
    const std::string&
    error () const noexcept {
        return error_;
    }

private:
    void                          drive (std::stop_token stop);
    void                          render ();
    Engine&                       engine_;
    std::unique_ptr<AudioBackend> output_;
    bool                          paced_;
    std::vector<float>            block_;
    std::vector<float>            loads_;
    std::binary_semaphore         requested_{ 0 }, rendered_{ 0 };
    std::int64_t                  presentation_  = 0;
    bool                          discontinuity_ = false;
    bool                          finished_      = false;
    std::atomic<bool>             failed_{ false };
    std::string                   error_;
    std::atomic<std::int64_t>     latency_{ 0 };
    std::atomic<std::uint64_t>    xruns_{ 0 };
    std::atomic<float>            average_{ 0 }, peak_{ 0 };
    std::jthread                  driver_;
};
}  // namespace bitvm
