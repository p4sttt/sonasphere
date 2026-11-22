#include "bitvm/sample.hpp"
#include "bitvm/proto/transport.hpp"

#include <algorithm>
#include <limits>
#ifdef BITVM_HAVE_SNDFILE
    #include <fcntl.h>
    #include <sndfile.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif

namespace bitvm
{
std::expected<LoadedSample, EngineError>
read_sample (const proto::BufLoad& request, std::uint64_t byte_limit) {
    using proto::ErrorCode;
#ifdef BITVM_HAVE_SNDFILE
    proto::Fd fd (::open (request.path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    if (!fd) {
        return std::unexpected (EngineError{ ErrorCode::io, "cannot open sample file" });
    }
    struct stat st{};
    if (fstat (fd.get(), &st) != 0 || !S_ISREG (st.st_mode)) {
        return std::unexpected (EngineError{ ErrorCode::io, "sample must be a regular file" });
    }
    SF_INFO                                        info{};
    std::unique_ptr<SNDFILE, decltype (&sf_close)> file (
        sf_open_fd (fd.get(), SFM_READ, &info, SF_FALSE),
        &sf_close
    );
    if (!file) {
        const int reason = sf_error (nullptr);
        if (reason == SF_ERR_SYSTEM) {
            return std::unexpected (EngineError{ ErrorCode::io, "cannot read sample file" });
        }
        return std::unexpected (
            EngineError{ ErrorCode::format, "unsupported or malformed sample format" }
        );
    }
    if (info.channels < 1 || info.channels > 16 || info.samplerate < 1 || info.frames < 0) {
        return std::unexpected (
            EngineError{ ErrorCode::format, "unsupported or malformed sample format" }
        );
    }
    if (request.start >= static_cast<std::uint64_t> (info.frames)) {
        return std::unexpected (EngineError{ ErrorCode::invalid_arg, "sample start outside file" });
    }
    const auto available = static_cast<std::uint64_t> (info.frames) - request.start;
    const auto frames =
        request.frames == 0 ? available : std::min<std::uint64_t> (available, request.frames);
    if (frames > std::numeric_limits<std::uint32_t>::max() ||
        frames > byte_limit / sizeof (float) / info.channels) {
        return std::unexpected (EngineError{ ErrorCode::limit, "buffer memory limit" });
    }
    LoadedSample result{ {},
                         static_cast<std::uint32_t> (frames),
                         static_cast<std::uint16_t> (info.channels),
                         static_cast<std::uint32_t> (info.samplerate) };
    result.samples.resize (frames * info.channels);
    if (sf_seek (file.get(), request.start, SEEK_SET) < 0 ||
        sf_readf_float (file.get(), result.samples.data(), result.frames) != result.frames) {
        return std::unexpected (EngineError{ ErrorCode::io, "cannot read sample file" });
    }
    return result;
#else
    (void)request;
    (void)byte_limit;
    return std::unexpected (
        EngineError{ ErrorCode::unsupported, "sample file loading is disabled" }
    );
#endif
}
}  // namespace bitvm
