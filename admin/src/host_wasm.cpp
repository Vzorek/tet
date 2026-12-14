// The admin's side of `tet studio` and `tet root`, for Node.js (tooling/src/admin.mjs;
// docs/admin-internals.md#tet-studio-and-tet-root): the workspace's core, the root's proxy without a root, and the full
// root on this computer, whose gateway's port JavaScript reads and writes.
#include "bricks/admin/root.hpp"
#include "../../computer/computer_root.hpp"
#include <emscripten.h>

EM_JS(bool, gateway_write, (const char* line, std::size_t size), {
    return Module.gateway.write(UTF8ToString(line, size));
});

namespace {
using bricks::tet::computer::ComputerRoot;

std::uint64_t now_ms() {
    static const double start = emscripten_get_now();
    // From 1, as a board's clock after boot.
    return 1 + static_cast<std::uint64_t>(emscripten_get_now() - start);
}

/// The full root's console in this process: it never needs resynchronising.
class ComputerConsole final : public bricks::admin::RootConsole {
  public:
    explicit ComputerConsole(ComputerRoot& root) : m_root(root) {}

    std::string exchange(std::string_view command) override {
        std::vector<std::string> lines;
        return listing(command, lines);
    }

    std::string listing(std::string_view command, std::vector<std::string>& lines) override {
        const auto text = m_root.answer(std::string(command), now_ms());
        std::size_t start = 0;

        for (std::size_t end; (end = text.find('\n', start)) != std::string::npos; start = end + 1)
            if (lines.size() < bricks::admin::max_listing_lines)
                lines.push_back(text.substr(start, end - start));

        return text.substr(start);
    }

    void resync() override {}

  private:
    ComputerRoot& m_root;
};

struct Computer {
    ComputerRoot root;
    ComputerConsole console{root};
    bricks::admin::RootProxy proxy{console};

    Computer(std::string directory, bool plays)
        : root(ComputerRoot::Config{.directory = std::move(directory), .plays = plays},
               [](std::string_view line) { return gateway_write(line.data(), line.size()); }) {}
};

std::unique_ptr<Computer> computer;
std::string result;

const char* answer(const bricks::admin::RootResult& r) {
    result = "{\"status\":" + std::to_string(r.status) + ",\"body\":" + r.body + "}";
    return result.c_str();
}
} // namespace

extern "C" {
/// The root's proxy with no root: it answers only what needs none, such as `inspect-package`.
EMSCRIPTEN_KEEPALIVE const char* offline_execute(const char* form) {
    static bricks::admin::RootProxy offline;
    return answer(offline.execute(form));
}

/// Starts the full root on this computer, its files in `directory`, its gateway one that also plays if `plays` is "1"; an
/// empty text if it started, else why not.
EMSCRIPTEN_KEEPALIVE const char* computer_open(const char* directory, const char* plays) {
    try {
        computer.reset();
        computer = std::make_unique<Computer>(directory, std::string_view(plays) == "1");
        result.clear();
    } catch (const std::exception& error) {
        computer.reset();
        result = error.what();
    }

    return result.c_str();
}

EMSCRIPTEN_KEEPALIVE void computer_close() {
    computer.reset();
}

/// Bytes from the gateway's port.
EMSCRIPTEN_KEEPALIVE void computer_feed(const char* bytes, std::size_t size) {
    if (computer)
        computer->root.feed(std::string_view(bytes, size), now_ms());
}

/// The gateway's port closed.
EMSCRIPTEN_KEEPALIVE void computer_lost() {
    if (computer)
        computer->root.lost();
}

/// Each pass, every 20 ms: the gateway, the root, its render tick, and what was written reaches the disk.
EMSCRIPTEN_KEEPALIVE void computer_poll() {
    if (computer)
        computer->root.poll(now_ms());
}

EMSCRIPTEN_KEEPALIVE const char* computer_execute(const char* form) {
    if (!computer)
        return offline_execute(form);

    return answer(computer->proxy.execute(form));
}
}
