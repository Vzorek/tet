#include "bricks/admin/stream_console.hpp"
#include <chrono>
#include <random>
#include <stdexcept>
namespace bricks::admin {
std::string StreamConsole::exchange(std::string_view command) {
    return ask(command, false);
}

std::string StreamConsole::listing(std::string_view command, std::vector<std::string>& lines) {
    return ask(command, false, &lines);
}

void StreamConsole::resync() {
    if (reopen_)
        reopen_();

    pending_.clear();
    // A root answers its commands in order, and answers a verb it does not know with that verb. So once it has answered
    // one that was never asked before, nothing older is still to come.
    if (!syncs_)
        syncs_ = std::random_device{}();

    const auto ask_new_verb = [this] { ask("sync" + std::to_string(++syncs_), true); };
    try {
        ask_new_verb();
    } catch (const std::exception&) {
        // It may have been glued to the end of a command that was cut off.
        ask_new_verb();
    }
}

std::string StreamConsole::ask(std::string_view command, bool skip_strays, std::vector<std::string>* lines) {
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
            if (end > 8192 && !skip_strays)
                throw std::runtime_error("Root console line too long");

            auto reply = pending_.substr(0, end);
            pending_.erase(0, end + 1);
            if (!reply.empty() && reply.back() == '\r')
                reply.pop_back();

            if ((verb == "status" && reply.starts_with("TET STATUS ")) || reply.starts_with("TET OK " + verb + " ") ||
                reply.starts_with("TET ERROR " + verb + ":"))
                return reply;

            if (skip_strays || hard_error_line(reply))
                continue;

            if (reply.starts_with("TET OK ") || reply.starts_with("TET ERROR ") || reply.starts_with("TET STATUS "))
                throw std::runtime_error("Unexpected root response");

            if (lines && lines->size() < max_listing_lines && reply.starts_with("TET "))
                lines->push_back(std::move(reply));

            continue;
        }

        if (pending_.size() > 8192) {
            if (!skip_strays)
                throw std::runtime_error("Root console line too long");

            pending_.clear();
        }

        std::uint8_t buffer[1024];
        auto n = transfer_(false, buffer, sizeof(buffer), remaining());
        if (n <= 0 || n > int(sizeof(buffer)))
            throw std::runtime_error("Root read failed or timed out");

        pending_.append(reinterpret_cast<char*>(buffer), n);
    }
}
} // namespace bricks::admin
