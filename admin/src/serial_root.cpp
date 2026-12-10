#include "bricks/admin/root.hpp"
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
SerialRootConsole::SerialRootConsole(const std::string& path) {
    fd_ = open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0)
        throw std::runtime_error("Cannot open root console");

    termios config{};
    if (flock(fd_, LOCK_EX | LOCK_NB) || tcgetattr(fd_, &config)) {
        close(fd_);
        throw std::runtime_error("Cannot exclusively own root console");
    }

    cfmakeraw(&config);
    cfsetispeed(&config, B115200);
    cfsetospeed(&config, B115200);
    config.c_cflag |= CLOCAL | CREAD;
    config.c_cflag &= ~(HUPCL | CRTSCTS);
    if (tcsetattr(fd_, TCSANOW, &config) || tcflush(fd_, TCIFLUSH) || ioctl(fd_, TIOCEXCL)) {
        close(fd_);
        throw std::runtime_error("Cannot configure root console");
    }
}

SerialRootConsole::~SerialRootConsole() {
    if (fd_ >= 0) {
        ioctl(fd_, TIOCNXCL);
        close(fd_);
    }
}

std::string SerialRootConsole::exchange(std::string_view command) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    auto wait = [&](short events) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0)
            throw std::runtime_error("Root console timed out");

        pollfd p{fd_, events, 0};
        const auto n = poll(&p, 1, static_cast<int>(remaining));
        if (n < 0 && errno == EINTR)
            return;

        if (n <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL)))
            throw std::runtime_error("Root console disconnected or timed out");
    };
    std::string output(command);
    output += '\n';
    std::size_t sent = 0;
    while (sent < output.size()) {
        wait(POLLOUT);
        auto n = write(fd_, output.data() + sent, output.size() - sent);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;

        if (n <= 0)
            throw std::runtime_error("Root console write failed");

        sent += n;
    }

    const auto verb = std::string(command.substr(0, command.find(' ')));
    const auto ok = "TET OK " + verb + " ", error = "TET ERROR " + verb + ":";
    for (;;) {
        if (Clock::now() >= deadline)
            throw std::runtime_error("Root console timed out");

        auto end = pending_.find('\n');
        if (end != std::string::npos) {
            if (end > 8192)
                throw std::runtime_error("Root console line too long");

            auto line = pending_.substr(0, end);
            pending_.erase(0, end + 1);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            if ((verb == "status" && line.starts_with("TET STATUS ")) || line.starts_with(ok) ||
                line.starts_with(error))
                return line;

            // Unexpected protocol responses indicate another writer or a stale reply.
            if (hard_error_line(line))
                continue;

            if (line.starts_with("TET OK ") || line.starts_with("TET ERROR ") || line.starts_with("TET STATUS "))
                throw std::runtime_error("Unexpected console response");

            continue;
        }

        if (pending_.size() > 8192)
            throw std::runtime_error("Root console line too long");

        wait(POLLIN);
        char buffer[1024];
        auto n = read(fd_, buffer, sizeof(buffer));
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;

        if (n <= 0)
            throw std::runtime_error("Root console read failed");

        pending_.append(buffer, n);
    }
}
} // namespace bricks::admin
