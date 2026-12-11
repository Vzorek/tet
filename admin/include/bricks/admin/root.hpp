#pragma once
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
namespace bricks::admin {
inline constexpr std::size_t root_request_limit = 2 * 64 * 1024 + 1024;
inline constexpr std::size_t max_listing_lines = 512;
inline constexpr std::size_t package_size_limit = 64 * 1024;
// Each exchange has a bounded deadline and ignores ordinary diagnostic lines.
// A transport failure must throw; the proxy then sends nothing more until `resync` succeeds.
class RootConsole {
  public:
    virtual ~RootConsole() = default;
    virtual std::string exchange(std::string_view command) = 0;
    /// `exchange` of a command that answers with other `TET ...` lines before its reply, which go to `lines`.
    virtual std::string listing(std::string_view, std::vector<std::string>&) {
        throw std::runtime_error("This console has no listings");
    }
    /// Puts the answers back in step with the commands after a failed exchange: once it returns, no answer to an
    /// earlier command is still to come (docs/root-control.md#ambiguity-and-recovery). Throws if the root is not there.
    virtual void resync() {
        throw std::runtime_error("This console cannot be resynchronised");
    }
};
// A root prints `TET ERROR <Name>` on its own when a hard error starts (no colon, one word);
// a reply to a command is `TET ERROR <verb>: <reason>`. Consoles skip the former as a
// diagnostic; `status` reports the hard error as `error=<Name>` (docs/root-control.md).
bool hard_error_line(std::string_view line);
struct RootResult {
    int status;
    std::string body;
};
// How long one `live` request may spend on its queries (docs/live-view.md#requests).
inline constexpr std::chrono::milliseconds live_budget{15000};
class RootProxy {
  public:
    RootProxy() = default;
    explicit RootProxy(RootConsole& console, std::chrono::milliseconds budget = live_budget)
        : console_(&console), budget_(budget) {}
    RootResult execute(std::string_view form);

  private:
    RootConsole* console_ = nullptr;
    std::chrono::milliseconds budget_ = live_budget;
    bool blocked_ = false;
};
} // namespace bricks::admin
