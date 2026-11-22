#include "device_output.hpp"

#include <alsa/asoundlib.h>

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
        int status = snd_pcm_open (&pcm_, "default", SND_PCM_STREAM_PLAYBACK, 0);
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
        return {};
    }

    std::expected<void, BackendError>
    write (std::span<const float> samples) override {
        if (!pcm_ || samples.size() % config_.channels != 0) {
            return std::unexpected (BackendError{ "invalid ALSA output write" });
        }
        while (!samples.empty()) {
            const auto frames = samples.size() / config_.channels;
            const auto n      = snd_pcm_writei (pcm_, samples.data(), frames);
            if (n < 0) {
                const int status = snd_pcm_recover (pcm_, static_cast<int> (n), 1);
                if (status < 0) {
                    return alsa_error ("write ALSA output", status);
                }
            } else if (n == 0) {
                return std::unexpected (BackendError{ "ALSA output made no progress" });
            } else {
                samples = samples.subspan (static_cast<std::size_t> (n) * config_.channels);
            }
        }
        return {};
    }

    std::expected<void, BackendError>
    finish () override {
        if (pcm_) {
            const int status = snd_pcm_drain (pcm_);
            if (status < 0) {
                return alsa_error ("drain ALSA output", status);
            }
            snd_pcm_close (pcm_);
            pcm_ = nullptr;
        }
        return {};
    }

private:
    snd_pcm_t* pcm_ = nullptr;
};

}  // namespace

std::expected<std::unique_ptr<AudioBackend>, BackendError>
open_device_output (AudioOutputConfig config) {
    return detail::open_output<AlsaOutput> (config);
}

}  // namespace bitvm
