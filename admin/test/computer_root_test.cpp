// The service's own full root (docs/full-root.md#on-a-computer), its radio a board played by this test at the other end of
// a pseudo-terminal: the root takes the board's identity, says so in `status` (capability, computer, link), sends its
// messages through it, loses it when the terminal closes and finds it again when a new one is at the same path.
#include "bricks/admin/computer_root.hpp"
#include "bricks/admin/root.hpp"
#include "bricks/tet/radio/bridge.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
namespace mesh = bricks::disnet::mesh;

/// The board's mesh: it takes everything, and keeps the first byte of each message.
struct Network {
    std::vector<std::uint8_t> kinds;
    bool writable(std::uint8_t) const {
        return true;
    }

    mesh::SendResult send(const mesh::SendOptions&, std::span<const std::uint8_t> payload) {
        kinds.push_back(payload[0]);
        return mesh::SendResult::Queued;
    }
};

/// A pseudo-terminal whose other end is at `link`, raw, its own end nonblocking.
int terminal(const std::filesystem::path& link) {
    const int fd = posix_openpt(O_RDWR | O_NOCTTY);
    assert(fd >= 0 && grantpt(fd) == 0 && unlockpt(fd) == 0);
    const std::string path = ptsname(fd);
    const int other = open(path.c_str(), O_RDWR | O_NOCTTY);
    termios raw{};
    tcgetattr(other, &raw);
    cfmakeraw(&raw);
    tcsetattr(other, TCSANOW, &raw);
    close(other);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    std::filesystem::remove(link);
    std::filesystem::create_symlink(path, link);
    return fd;
}

struct Board {
    Network network;
    bricks::tet::bridge::Board<Network> bridge;
    int fd;
    std::string pending;

    explicit Board(int terminal)
        : bridge(network, [this](std::string_view line) {
              std::string out(line);
              out += '\n';
              (void)!::write(fd, out.data(), out.size());
          }),
          fd(terminal) {}

    /// Answers what the computer said.
    void serve(std::uint64_t now) {
        char buffer[4096];
        ssize_t n;
        while ((n = ::read(fd, buffer, sizeof buffer)) > 0)
            pending.append(buffer, static_cast<std::size_t>(n));

        for (std::size_t end; (end = pending.find('\n')) != std::string::npos;) {
            const auto line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (!bridge.command(line, now, {.mac = 0x0a0b0c0d0e0f, .type = "semaphore", .air = {}}))
                std::fprintf(stderr, "not the bridge's: %s\n", line.c_str());
        }

        bridge.poll(now);
    }
};

std::uint64_t now_ms() {
    static const auto start = std::chrono::steady_clock::now();
    return 1 + static_cast<std::uint64_t>(
                   std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

/// Serves `board` until `done`, for at most `seconds`.
bool until(Board& board, std::function<bool()> done, int seconds) {
    for (const auto end = now_ms() + 1000u * seconds; now_ms() < end;) {
        board.serve(now_ms());
        if (done())
            return true;

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    return false;
}

std::string status(bricks::admin::ComputerRootConsole& console) {
    return console.exchange("status");
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::filesystem::path work = argv[1];
    std::filesystem::remove_all(work);
    std::filesystem::create_directories(work);
    const auto port = work / "port";

    auto board = std::make_unique<Board>(terminal(port));
    using bricks::admin::ComputerRootConsole;
    ComputerRootConsole console(ComputerRootConsole::serial(port.string()), work / "full-root");
    bricks::admin::RootProxy proxy(console);

    // Before the board's first answer there is no root.
    assert(until(*board, [&] { return status(console).find("link=up") != std::string::npos; }, 10));
    assert(status(console).find("mac=0a0b0c0d0e0f root=1 ") != std::string::npos);
    assert(std::filesystem::exists(work / "full-root" / "journal"));
    const auto shown = proxy.execute("op=status");
    assert(shown.status == 200);
    assert(shown.body.find("\"capability\":\"full\"") != std::string::npos);
    assert(shown.body.find("\"computer\":true") != std::string::npos);
    assert(shown.body.find("\"linked\":true") != std::string::npos);

    // It offers itself to its neighbors through the board, as a root does every 2 s.
    assert(until(*board, [&] { return std::ranges::count(board->network.kinds, 'A') >= 1; }, 5));

    // Unplugged: the radio is lost, the root goes on.
    close(board->fd);
    board.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(3000));
    const auto down = status(console);
    assert(down.find("link=down") != std::string::npos);
    assert(down.find("radio is unplugged") != std::string::npos);
    assert(proxy.execute("op=status").body.find("\"linked\":false") != std::string::npos);

    // Plugged in again, at the same path.
    board = std::make_unique<Board>(terminal(port));
    assert(until(*board, [&] { return status(console).find("link=up") != std::string::npos; }, 10));
    std::cout << "admin computer root: linked, unplugged, linked again\n";
    return 0;
}
