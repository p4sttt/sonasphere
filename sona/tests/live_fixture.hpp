#pragma once
#include <gtest/gtest.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <thread>
#include "sona/calendar.hpp"

namespace sona::test
{
using namespace std::chrono_literals;
namespace fs = std::filesystem;
class LiveSession : public ::testing::Test {
protected:
    fs::path                   dir_;
    std::optional<std::string> previous_;
    ConnectionOptions          options_;
    void
    SetUp () override {
        char path[] = "/tmp/sona-live-XXXXXX";
        ASSERT_TRUE (mkdtemp (path));
        dir_ = path;
        if (auto old = getenv ("XDG_RUNTIME_DIR")) {
            previous_ = old;
        }
        ASSERT_EQ (setenv ("XDG_RUNTIME_DIR", path, 1), 0);
        options_ = { "music", true, (dir_ / "daemon").string(), 255 };
        std::ofstream script (options_.executable);
        script << "#!/bin/sh\necho $$ > \"$XDG_RUNTIME_DIR/pid\"\nexec \"$SONA_TEST_DAEMON\" "
                  "--output \"$XDG_RUNTIME_DIR/out.wav\" \"$@\"\n";
        script.close();
        fs::permissions (options_.executable, fs::perms::owner_all);
    }
    void
    stop () {
        std::ifstream pidfile (dir_ / "pid");
        pid_t         pid = 0;
        if (!(pidfile >> pid)) {
            return;
        }
        ASSERT_GT (pid, 1);
        EXPECT_EQ (kill (pid, SIGTERM), 0);
        for (int i = 0; i < 500 && kill (pid, 0) == 0; ++i) {
            std::this_thread::sleep_for (10ms);
        }
        EXPECT_EQ (kill (pid, 0), -1);
        fs::remove (dir_ / "pid");
    }
    void
    TearDown () override {
        stop();
        if (previous_) {
            setenv ("XDG_RUNTIME_DIR", previous_->c_str(), 1);
        } else {
            unsetenv ("XDG_RUNTIME_DIR");
        }
        fs::remove_all (dir_);
    }
};

}  // namespace sona::test
