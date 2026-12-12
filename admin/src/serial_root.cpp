#include "bricks/admin/serial_root.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <stdexcept>

namespace bricks::admin {
SerialRootConsole::SerialRootConsole(const std::string& path)
    : path_(path), stream_([this](bool write, std::uint8_t* bytes, std::size_t size,
                                  int timeout_ms) { return transfer(write, bytes, size, timeout_ms); },
                           [this] {
                               close();
                               open();
                           }) {
    open();
}

SerialRootConsole::~SerialRootConsole() {
    close();
}

int open_serial(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        throw std::runtime_error("Cannot open root console");

    termios config{};
    if (flock(fd, LOCK_EX | LOCK_NB) || tcgetattr(fd, &config)) {
        ::close(fd);
        throw std::runtime_error("Cannot exclusively own root console");
    }

    cfmakeraw(&config);
    cfsetispeed(&config, B115200);
    cfsetospeed(&config, B115200);
    config.c_cflag |= CLOCAL | CREAD;
    config.c_cflag &= ~(HUPCL | CRTSCTS);
    if (tcsetattr(fd, TCSANOW, &config) || tcflush(fd, TCIFLUSH) || ioctl(fd, TIOCEXCL)) {
        close_serial(fd);
        throw std::runtime_error("Cannot configure root console");
    }

    return fd;
}

void close_serial(int fd) {
    if (fd < 0)
        return;

    // Until this, the terminal refuses to be opened again.
    ioctl(fd, TIOCNXCL);
    ::close(fd);
}

void SerialRootConsole::open() {
    fd_ = open_serial(path_);
}

void SerialRootConsole::close() {
    close_serial(fd_);
    fd_ = -1;
}

int SerialRootConsole::transfer(bool write, std::uint8_t* bytes, std::size_t size, int timeout_ms) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return -1;

        pollfd p{fd_, static_cast<short>(write ? POLLOUT : POLLIN), 0};
        const auto ready = poll(&p, 1, static_cast<int>(left));
        if (ready < 0 && errno == EINTR)
            continue;

        if (ready <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL)))
            return -1;

        const auto n = write ? ::write(fd_, bytes, size) : ::read(fd_, bytes, size);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;

        return static_cast<int>(n);
    }
}
} // namespace bricks::admin
