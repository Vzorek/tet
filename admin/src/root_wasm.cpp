// The root's proxy for a page: the same one as the service's, over bytes that JavaScript carries (offline/root-link.js).
#include "bricks/admin/stream_console.hpp"
#include <emscripten.h>

EM_ASYNC_JS(int, link_transfer, (bool write, std::uint8_t* bytes, std::size_t size, int timeout_ms), {
    try {
        if (write)
            return await Module.link.write(HEAPU8.slice(bytes, bytes + size), timeout_ms);

        const got = await Module.link.read(size, timeout_ms);
        HEAPU8.set(got, bytes);
        return got.length;
    } catch {
        return -1;
    }
});

EM_ASYNC_JS(bool, link_open, (), {
    try {
        await Module.link.open();
        return true;
    } catch {
        return false;
    }
});

// Whether the link is open, and to the port that is now chosen.
EM_JS(bool, link_alive, (), { return Module.link.alive(); });

namespace {
using namespace bricks::admin;

class PageConsole final : public RootConsole {
  public:
    std::string exchange(std::string_view command) override {
        begin();
        return stream_.exchange(command);
    }

    std::string listing(std::string_view command, std::vector<std::string>& lines) override {
        begin();
        return stream_.listing(command, lines);
    }

    void resync() override {
        if (!sync_as_is())
            stream_.resync();

        open_ = true;
    }

  private:
    StreamConsole stream_{link_transfer, [] {
                              if (!link_open())
                                  throw std::runtime_error("Cannot open root console");
                          }};
    bool open_ = false;

    /// Opening a port anew can reset a board, so one that is only out of step is not.
    bool sync_as_is() {
        if (!link_alive())
            return false;

        try {
            stream_.sync();
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }

    /// Another page may have left while the root was answering it.
    void begin() {
        if (!open_)
            resync();
    }
};
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE const char* root_execute(const char* form) {
    static PageConsole console;
    static RootProxy proxy(console);
    static std::string result;
    const auto [status, body] = proxy.execute(form);
    result = "{\"status\":" + std::to_string(status) + ",\"body\":" + body + "}";
    return result.c_str();
}
