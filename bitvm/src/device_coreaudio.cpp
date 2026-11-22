#include "device_output.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

namespace bitvm
{
namespace
{
using namespace std::chrono_literals;

std::unexpected<BackendError>
queue_error (const char* operation, OSStatus status) {
    if (status == kAudioQueueErr_InvalidDevice) {
        return std::unexpected (
            BackendError{ std::string (operation) + ": no usable Core Audio output device" }
        );
    }
    return std::unexpected (
        BackendError{ std::string (operation) + " (Core Audio status " + std::to_string (status) +
                      ")" }
    );
}

class CoreAudioOutput final : public AudioBackend {
public:
    using AudioBackend::AudioBackend;

    ~CoreAudioOutput () override {
        if (queue_) {
            if (timeline_) {
                AudioQueueDisposeTimeline (queue_, timeline_);
            }
            AudioQueueDispose (queue_, true);
        }
    }

    std::expected<void, BackendError>
    open () {
        mach_timebase_info (&timebase_);
        AudioStreamBasicDescription format{};
        format.mFormatID         = kAudioFormatLinearPCM;
        format.mFormatFlags      = kAudioFormatFlagsNativeFloatPacked;
        format.mSampleRate       = config_.sample_rate;
        format.mChannelsPerFrame = config_.channels;
        format.mFramesPerPacket  = 1;
        format.mBitsPerChannel   = 32;
        format.mBytesPerPacket = format.mBytesPerFrame = sizeof (float) * config_.channels;
        auto status =
            AudioQueueNewOutput (&format, release_buffer, nullptr, nullptr, nullptr, 0, &queue_);
        if (status != noErr) {
            return queue_error ("open default output", status);
        }
        const auto capacity = std::max (1U, config_.sample_rate / 100) * format.mBytesPerFrame;
        status              = AudioQueueCreateTimeline (queue_, &timeline_);
        if (status != noErr) {
            return queue_error ("create output timeline", status);
        }
        for (auto& slot : slots_) {
            status = AudioQueueAllocateBuffer (queue_, capacity, &slot.buffer);
            if (status != noErr) {
                return queue_error ("allocate output buffer", status);
            }
            slot.buffer->mUserData = &slot;
        }
        return {};
    }

    OutputTiming
    timing () noexcept override {
        AudioTimeStamp stamp{};
        Boolean        discontinuity = false;
        if (started_ &&
            AudioQueueGetCurrentTime (queue_, timeline_, &stamp, &discontinuity) == noErr &&
            (stamp.mFlags & kAudioTimeStampSampleTimeValid)) {
            auto played = static_cast<std::int64_t> (stamp.mSampleTime);
            if (stamp.mFlags & kAudioTimeStampHostTimeValid) {
                const double delta_ticks = static_cast<double> (mach_absolute_time()) -
                                           static_cast<double> (stamp.mHostTime);
                played += static_cast<std::int64_t> (
                    delta_ticks * timebase_.numer / timebase_.denom * config_.sample_rate / 1e9
                );
            }
            if (discontinuity) {
                std::int64_t queued = used_;
                for (auto& slot : slots_) {
                    if (slot.queued.load (std::memory_order_acquire)) {
                        queued += slot.buffer->mAudioDataByteSize;
                    }
                }
                submitted_ = played + queued / (static_cast<std::int64_t> (sizeof (float)) *
                                                config_.channels);
                ++xruns_;
            }
            if (played > submitted_ && !starved_) {
                ++xruns_;
                starved_ = true;
            }
            if (played <= submitted_) {
                starved_ = false;
            }
            if (played > submitted_) {
                submitted_ = played;
            }
            return { (submitted_ - played) * 1000000000 / config_.sample_rate, xruns_ };
        }
        const auto queued =
            std::min<std::int64_t> (submitted_, 3 * std::max (1U, config_.sample_rate / 100));
        return { queued * 1000000000 / config_.sample_rate, xruns_ };
    }

    std::expected<void, BackendError>
    write (std::span<const float> samples) override {
        if (!queue_ || samples.size() % config_.channels != 0) {
            return std::unexpected (BackendError{ "invalid Core Audio output write" });
        }
        auto bytes = std::as_bytes (samples);
        while (!bytes.empty()) {
            auto& slot = slots_[next_];
            if (slot.queued.load (std::memory_order_acquire)) {
                const auto deadline = std::chrono::steady_clock::now() + 5s;
                while (slot.queued.load (std::memory_order_acquire)) {
                    if (std::chrono::steady_clock::now() >= deadline) {
                        return std::unexpected (
                            BackendError{ "Core Audio stopped returning buffers" }
                        );
                    }
                    std::this_thread::sleep_for (1ms);
                }
            }
            const auto capacity    = slot.buffer->mAudioDataBytesCapacity;
            const auto count       = std::min<std::size_t> (bytes.size(), capacity - used_);
            auto*      destination = static_cast<std::byte*> (slot.buffer->mAudioData);
            std::memcpy (destination + used_, bytes.data(), count);
            used_ += static_cast<UInt32> (count);
            submitted_ += count / (sizeof (float) * config_.channels);
            bytes = bytes.subspan (count);
            if (used_ == capacity) {
                if (auto result = enqueue(); !result) {
                    return result;
                }
            }
        }
        return {};
    }

    std::expected<void, BackendError>
    finish () override {
        if (!queue_) {
            return {};
        }
        if (used_ != 0) {
            if (auto result = enqueue(); !result) {
                return result;
            }
        }
        if (!started_ && next_ != 0) {
            if (auto result = start(); !result) {
                return result;
            }
        }
        if (started_) {
            auto status = AudioQueueStop (queue_, false);
            if (status != noErr) {
                return queue_error ("drain output", status);
            }
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (true) {
                UInt32 running = 0;
                UInt32 size    = sizeof (running);
                status =
                    AudioQueueGetProperty (queue_, kAudioQueueProperty_IsRunning, &running, &size);
                if (status != noErr) {
                    return queue_error ("query output state", status);
                }
                if (!running) {
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    return std::unexpected (BackendError{ "timed out draining Core Audio output" });
                }
                std::this_thread::sleep_for (1ms);
            }
        }
        if (timeline_) {
            const auto status = AudioQueueDisposeTimeline (queue_, timeline_);
            if (status != noErr) {
                return queue_error ("dispose output timeline", status);
            }
            timeline_ = nullptr;
        }
        const auto status = AudioQueueDispose (queue_, true);
        if (status != noErr) {
            return queue_error ("close output", status);
        }
        queue_ = nullptr;
        return {};
    }

private:
    struct Slot {
        AudioQueueBufferRef buffer = nullptr;
        std::atomic<bool>   queued{ false };
    };
    static_assert (std::atomic<bool>::is_always_lock_free);

    static void
    release_buffer (void*, AudioQueueRef, AudioQueueBufferRef buffer) noexcept {
        static_cast<Slot*> (buffer->mUserData)->queued.store (false, std::memory_order_release);
    }

    std::expected<void, BackendError>
    start () {
        const auto status = AudioQueueStart (queue_, nullptr);
        if (status != noErr) {
            return queue_error ("start output", status);
        }
        started_ = true;
        return {};
    }

    std::expected<void, BackendError>
    enqueue () {
        auto& slot                      = slots_[next_];
        slot.buffer->mAudioDataByteSize = used_;
        slot.queued.store (true, std::memory_order_release);
        const auto status = AudioQueueEnqueueBuffer (queue_, slot.buffer, 0, nullptr);
        if (status != noErr) {
            slot.queued.store (false, std::memory_order_relaxed);
            return queue_error ("enqueue output buffer", status);
        }
        used_ = 0;
        next_ = (next_ + 1) % slots_.size();
        if (!started_ && next_ == 0) {
            return start();
        }
        return {};
    }

    mach_timebase_info_data_t timebase_{};
    AudioQueueTimelineRef     timeline_  = nullptr;
    std::int64_t              submitted_ = 0;
    bool                      starved_   = false;
    std::uint64_t             xruns_     = 0;
    AudioQueueRef             queue_     = nullptr;
    std::array<Slot, 3>       slots_{};
    std::size_t               next_    = 0;
    UInt32                    used_    = 0;
    bool                      started_ = false;
};

}  // namespace

std::expected<std::unique_ptr<AudioBackend>, BackendError>
open_device_output (AudioOutputConfig config) {
    return detail::open_output<CoreAudioOutput> (config);
}

}  // namespace bitvm
