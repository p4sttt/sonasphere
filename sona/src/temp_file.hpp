#pragma once
#include <unistd.h>
#include <filesystem>
#include <system_error>

namespace sona::lang
{
// keep temporary output on the destination filesystem for atomic replacement.
class TempFile {
    std::filesystem::path path_;

public:
    explicit TempFile (const std::filesystem::path& directory, std::string suffix = {}) {
        auto name = (directory / (".sona-XXXXXX" + suffix)).string();
        auto fd   = mkstemps (name.data(), static_cast<int> (suffix.size()));
        if (fd == -1)
            throw std::system_error (
                errno,
                std::generic_category(),
                "create temporary file in " + directory.string()
            );
        close (fd);
        path_ = name;
    }
    ~TempFile () {
        std::error_code ec;
        std::filesystem::remove (path_, ec);
    }
    TempFile (const TempFile&)            = delete;
    TempFile& operator= (const TempFile&) = delete;
    const std::filesystem::path&
    path () const {
        return path_;
    }
};
}  // namespace sona::lang
