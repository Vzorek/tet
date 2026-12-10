#include "bricks/admin/stream_console.hpp"
#include <chrono>
#include <stdexcept>
namespace bricks::admin {
std::string StreamConsole::exchange(std::string_view command) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    auto remaining = [&] {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (ms <= 0)
            throw std::runtime_error("Root transport timed out");

        return static_cast<int>(ms);
    };
    std::string line(command);
    line += '\n';
    std::size_t offset = 0;
    while (offset < line.size()) {
        auto n =
            transfer_(true, reinterpret_cast<std::uint8_t*>(line.data() + offset), line.size() - offset, remaining());
        if (n <= 0 || static_cast<std::size_t>(n) > line.size() - offset)
            throw std::runtime_error("Root write failed");

        offset += n;
    }

    const auto verb = std::string(command.substr(0, command.find(' ')));
    for (;;) {
        remaining();
        auto end = pending_.find('\n');
        if (end != std::string::npos) {
            if (end > 8192)
                throw std::runtime_error("Root console line too long");

            auto reply = pending_.substr(0, end);
            pending_.erase(0, end + 1);
            if (!reply.empty() && reply.back() == '\r')
                reply.pop_back();

            if ((verb == "status" && reply.starts_with("TET STATUS ")) || reply.starts_with("TET OK " + verb + " ") ||
                reply.starts_with("TET ERROR " + verb + ":"))
                return reply;

            if (hard_error_line(reply))
                continue;

            if (reply.starts_with("TET OK ") || reply.starts_with("TET ERROR ") || reply.starts_with("TET STATUS "))
                throw std::runtime_error("Unexpected root response");

            continue;
        }

        if (pending_.size() > 8192)
            throw std::runtime_error("Root console line too long");

        std::uint8_t buffer[1024];
        auto n = transfer_(false, buffer, sizeof(buffer), remaining());
        if (n <= 0 || n > int(sizeof(buffer)))
            throw std::runtime_error("Root read failed or timed out");

        pending_.append(reinterpret_cast<char*>(buffer), n);
    }
}
} // namespace bricks::admin
