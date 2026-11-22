#include "device_output.hpp"

#include <alsa/asoundlib.h>
#include <chrono>

namespace bitvm
{
namespace
{

std::unexpected<BackendError>
alsa_error (const char* operation, int code) {
    return std::unexpected (BackendError{ std::string (operation) + ": " + snd_strerror (code) });
}

class AlsaOutput final : public AudioBackend {
public:
    using AudioBackend::AudioBackend;

    ~AlsaOutput () override {
        if (pcm_) {
            snd_pcm_drop (pcm_);
            snd_pcm_close (pcm_);
        }
    }

    std::expected<void, BackendError>
    open () {
        int status = snd_pcm_open (&pcm_, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
        if (status < 0) {
            return alsa_error ("open default ALSA output", status);
        }
        status = snd_pcm_set_params (
            pcm_,
            SND_PCM_FORMAT_FLOAT,
            SND_PCM_ACCESS_RW_INTERLEAVED,
            config_.channels,
            config_.sample_rate,
            1,
            40000
        );
        if (status < 0) {
            return alsa_error ("configure ALSA output", status);
        }
        snd_pcm_sw_params_t* sw;
        snd_pcm_sw_params_alloca (&sw);
        timestamped_ =
            snd_pcm_sw_params_current (pcm_, sw) == 0 &&
            snd_pcm_sw_params_set_tstamp_mode (pcm_, sw, SND_PCM_TSTAMP_ENABLE) == 0 &&
            snd_pcm_sw_params_set_tstamp_type (pcm_, sw, SND_PCM_TSTAMP_TYPE_MONOTONIC) == 0 &&
            snd_pcm_sw_params (pcm_, sw) == 0;
        return {};
    }

    OutputTiming
    timing () noexcept override {
        // read delay and its host timestamp from the same driver observation when supported.
        if (timestamped_ && pcm_) {
            snd_pcm_status_t* status;
            snd_pcm_status_alloca (&status);
            if (snd_pcm_status (pcm_, status) == 0) {
                snd_htimestamp_t stamp{};
                snd_pcm_status_get_htstamp (status, &stamp);
                const auto delay = snd_pcm_status_get_delay (status);
                if (stamp.tv_sec > 0 && delay >= 0) {
                    return { static_cast<std::int64_t> (delay) * 1000000000 / config_.sample_rate,
                             xruns_,
                             static_cast<std::int64_t> (stamp.tv_sec) * 1000000000 +
                                 stamp.tv_nsec };
                }
            }
        }
        snd_pcm_sframes_t delay = 0;
        if (pcm_ && snd_pcm_delay (pcm_, &delay) == 0 && delay > 0) {
            return { static_cast<std::int64_t> (delay) * 1000000000 / config_.sample_rate, xruns_ };
        }
        return { 0, xruns_ };
    }

    std::expected<void, BackendError>
    write (std::span<const float> samples) override {
        if (!pcm_ || samples.size() % config_.channels != 0) {
            return std::unexpected (BackendError{ "invalid ALSA output write" });
        }
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (2);
        while (!samples.empty()) {
            const auto frames = samples.size() / config_.channels;
            const auto n      = snd_pcm_writei (pcm_, samples.data(), frames);
            if (n == -EAGAIN || n == -EINTR) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return alsa_error ("ALSA write timeout", -ETIMEDOUT);
                }
                snd_pcm_wait (pcm_, 20);
                continue;
            }
            if (n < 0) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return alsa_error ("recover ALSA output", static_cast<int> (n));
                }
                if (n == -EPIPE) {
                    ++xruns_;
                }
                const int status = n == -ESTRPIPE ? snd_pcm_prepare (pcm_) :
                                                    snd_pcm_recover (pcm_, static_cast<int> (n), 1);
                if (status < 0) {
                    return alsa_error ("write ALSA output", status);
                }
            } else if (n == 0) {
                return std::unexpected (BackendError{ "ALSA output made no progress" });
            } else {
                deadline = std::chrono::steady_clock::now() + std::chrono::seconds (2);
                samples  = samples.subspan (static_cast<std::size_t> (n) * config_.channels);
            }
        }
        return {};
    }

    std::expected<void, BackendError>
    finish () override {
        if (pcm_) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (2);
            int        status   = snd_pcm_drain (pcm_);
            while ((status == -EAGAIN || status == -EINTR) &&
                   std::chrono::steady_clock::now() < deadline) {
                snd_pcm_wait (pcm_, 20);
                status = snd_pcm_drain (pcm_);
            }
            if (status < 0) {
                return alsa_error ("drain ALSA output", status);
            }
            snd_pcm_close (pcm_);
            pcm_ = nullptr;
        }
        return {};
    }

private:
    bool          timestamped_ = false;
    std::uint64_t xruns_       = 0;
    snd_pcm_t*    pcm_         = nullptr;
};

}  // namespace

std::expected<std::unique_ptr<AudioBackend>, BackendError>
open_device_output (AudioOutputConfig config) {
    return detail::open_output<AlsaOutput> (config);
}

}  // namespace bitvm
