#include "playback.hpp"
#include <pthread.h>
#include <time.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include "bitvm/time_map.hpp"

namespace bitvm
{
std::int64_t
monotonic_ns () noexcept {
    timespec ts{};
    clock_gettime (CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t> (ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

PlaybackStatus::PlaybackStatus (const EngineConfig& config) :
    rate_ (config.sample_rate),
    block_size_ (config.block_size),
    loads_ ((rate_ + block_size_ - 1) / block_size_) {}

void
PlaybackStatus::record_load (std::uint32_t frames, std::int64_t elapsed_ns) noexcept {
    if (frames == 0) {
        return;
    }
    const auto load =
        static_cast<float> (static_cast<double> (elapsed_ns) * rate_ / (1e9 * frames));
    // weight variable callback periods by frames in the rolling one-second window.
    while (frames > 0) {
        const auto take = std::min (frames, block_size_ - partial_frames_);
        partial_sum_ += static_cast<double> (load) * take;
        partial_frames_ += take;
        frames -= take;
        if (partial_frames_ == block_size_) {
            const auto block_load = static_cast<float> (partial_sum_ / block_size_);
            sum_ += static_cast<double> (block_load) - static_cast<double> (loads_[cursor_]);
            loads_[cursor_] = block_load;
            cursor_         = (cursor_ + 1) % loads_.size();
            count_          = std::min (count_ + 1, loads_.size());
            partial_sum_    = 0;
            partial_frames_ = 0;
        }
    }
    if (count_ != 0) {
        average_.store (static_cast<float> (sum_ / count_), std::memory_order_relaxed);
    }
    float peak = peak_.load (std::memory_order_relaxed);
    while (load > peak && !peak_.compare_exchange_strong (peak, load, std::memory_order_relaxed)) {}
}

Playback::Playback (Engine& engine, std::unique_ptr<AudioBackend> output, bool paced) :
    PlaybackStatus (engine.config()),
    engine_ (engine),
    output_ (std::move (output)),
    paced_ (paced),
    block_ (std::size_t{ engine.config().block_size } * engine.config().out_channels) {
    engine_.start_live (monotonic_ns());
    driver_ = std::jthread ([this] (std::stop_token stop) {
        drive (stop);
    });
}
Playback::~Playback () {
    stop();
}
void
Playback::stop () {
    if (driver_.joinable()) {
        driver_.request_stop();
        driver_.join();
    }
}
void
Playback::drive (std::stop_token stop) {
    try {
        std::jthread dsp ([this] {
            render();
        });
        struct Join {
            Playback& self;
            ~Join () {
                self.finished_ = true;
                self.requested_.release();
            }
        } shutdown{ *this };
#ifdef __linux__
        sched_param priority{};
        priority.sched_priority = sched_get_priority_min (SCHED_FIFO);
        if (pthread_setschedparam (dsp.native_handle(), SCHED_FIFO, &priority) != 0) {
            std::fputs ("bitvmd: realtime scheduling unavailable\n", stderr);
        }
#endif
        const auto&   config = engine_.config();
        TimeMap       host_clock (config.sample_rate, monotonic_ns());
        std::uint64_t frames = 0, previous_xruns = 0;
        while (!stop.stop_requested()) {
            auto       timing = output_->timing();
            const auto now    = monotonic_ns();
            // devices with queued samples set the pace. a file or a null pcm needs host pacing.
            if (!paced_ && timing.delay_ns > 0) {
                host_clock.observe (frames, now, true);
            }
            const auto schedule = host_clock.ns_at (frames);
            if (schedule > now) {
                std::this_thread::sleep_for (std::chrono::nanoseconds (schedule - now));
            }
            const auto observation = timing.observed_ns > 0 ? timing.observed_ns : monotonic_ns();
            const auto audible     = observation + timing.delay_ns;
            latency_.store (std::max<std::int64_t> (0, audible - monotonic_ns()));
            xruns_.store (timing.xruns);
            presentation_  = paced_ ? schedule : audible;
            discontinuity_ = previous_xruns != timing.xruns;
            previous_xruns = timing.xruns;
            requested_.release();
            rendered_.acquire();
            if (auto ok = output_->write (block_); !ok) {
                error_ = ok.error().message;
                break;
            }
            frames += config.block_size;
        }
        if (auto ok = output_->finish(); !ok && error_.empty()) {
            error_ = ok.error().message;
        }
    } catch (const std::exception& ex) {
        error_ = ex.what();
    }
    if (!error_.empty()) {
        failed_.store (true);
    }
}
void
Playback::render () {
#ifdef __APPLE__
    pthread_set_qos_class_self_np (QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    const auto& config = engine_.config();
    while (true) {
        requested_.acquire();
        if (finished_) {
            break;
        }
        const auto begin = monotonic_ns();
        engine_.observe_presentation (presentation_, discontinuity_);
        engine_.process (block_, config.block_size);
        record_load (config.block_size, monotonic_ns() - begin);
        rendered_.release();
    }
}
void
PlaybackStatus::update_status (proto::StatusInfo& info) {
    info.now_ns   = monotonic_ns();
    info.cpu_avg  = average_.load();
    info.cpu_peak = peak_.exchange (0);
    info.xruns    = xruns();
}
}  // namespace bitvm
