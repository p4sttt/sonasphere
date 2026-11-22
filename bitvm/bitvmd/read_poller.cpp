#include "read_poller.hpp"
#include <cerrno>
#include <system_error>
#ifdef __linux__
    #include <sys/epoll.h>
#else
    #include <fcntl.h>
    #include <sys/event.h>
#endif

namespace bitvm
{
namespace
{
void
check (int status, const char* operation) {
    if (status < 0) {
        throw std::system_error (errno, std::generic_category(), operation);
    }
}
}  // namespace
ReadPoller::ReadPoller () {
#ifdef __linux__
    poller_.reset (epoll_create1 (EPOLL_CLOEXEC));
    check (poller_.get(), "epoll_create1");
#else
    poller_.reset (kqueue());
    check (poller_.get(), "kqueue");
    check (fcntl (poller_.get(), F_SETFD, FD_CLOEXEC), "fcntl");
#endif
}
void
ReadPoller::watch (int fd, void* token) {
#ifdef __linux__
    epoll_event event{};
    event.events   = EPOLLIN;
    event.data.ptr = token;
    check (epoll_ctl (poller_.get(), EPOLL_CTL_ADD, fd, &event), "register reader");
#else
    struct kevent event;
    EV_SET (&event, fd, EVFILT_READ, EV_ADD, 0, 0, token);
    check (kevent (poller_.get(), &event, 1, nullptr, 0, nullptr), "register reader");
#endif
}
void
ReadPoller::pause (int fd) {
#ifdef __linux__
    check (epoll_ctl (poller_.get(), EPOLL_CTL_DEL, fd, nullptr), "pause reader");
#else
    struct kevent event;
    EV_SET (&event, fd, EVFILT_READ, EV_DELETE, 0, 0, nullptr);
    check (kevent (poller_.get(), &event, 1, nullptr, 0, nullptr), "pause reader");
#endif
}
std::span<void*>
ReadPoller::ready () {
#ifdef __linux__
    std::array<epoll_event, 64> events;
    int                         count = epoll_wait (poller_.get(), events.data(), events.size(), 2);
#else
    std::array<struct kevent, 64> events;
    timespec                      timeout{ 0, 2000000 };
    int count = kevent (poller_.get(), nullptr, 0, events.data(), events.size(), &timeout);
#endif
    if (count < 0 && errno == EINTR) {
        return {};
    }
    check (count, "wait for sockets");
    for (int i = 0; i < count; ++i) {
#ifdef __linux__
        tokens_[i] = events[i].data.ptr;
#else
        tokens_[i] = events[i].udata;
#endif
    }
    return std::span (tokens_).first (static_cast<std::size_t> (count));
}
}  // namespace bitvm
