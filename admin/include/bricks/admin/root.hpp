#pragma once
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
namespace bricks::admin {
inline constexpr std::size_t root_request_limit = 2 * 64 * 1024 + 1024;
inline constexpr std::size_t package_size_limit = 64 * 1024;
// Each exchange has a bounded deadline and ignores ordinary diagnostic lines.
// A transport failure must throw; the proxy then refuses further commands.
class RootConsole {
  public:
    virtual ~RootConsole() = default;
    virtual std::string exchange(std::string_view command) = 0;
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
// POSIX host adapter; path is trusted startup configuration, never HTTP input.
class SerialRootConsole final : public RootConsole {
  public:
    explicit SerialRootConsole(const std::string& path);
    ~SerialRootConsole() override;
    SerialRootConsole(const SerialRootConsole&) = delete;
    SerialRootConsole& operator=(const SerialRootConsole&) = delete;
    std::string exchange(std::string_view command) override;

  private:
    int fd_ = -1;
    std::string pending_;
};
} // namespace bricks::admin
