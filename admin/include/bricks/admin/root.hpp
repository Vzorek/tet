#pragma once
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
struct RootResult {
    int status;
    std::string body;
};
class RootProxy {
  public:
    RootProxy() = default;
    explicit RootProxy(RootConsole& console) : console_(&console) {}
    RootResult execute(std::string_view form);

  private:
    RootConsole* console_ = nullptr;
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
