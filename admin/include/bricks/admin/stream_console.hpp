#pragma once
#include "bricks/admin/root.hpp"
#include <functional>
#include <cstdint>
namespace bricks::admin {
// Byte transport callback: bounded read/write, return byte count or <=0 on failure.
// USB/UART adapters own permissions, endpoints and their transport's lifecycle.
class StreamConsole final : public RootConsole {
  public:
    using Transfer = std::function<int(bool, std::uint8_t*, std::size_t, int)>;
    /// `reopen` opens the transport anew, for one that was unplugged; without it the transport is left as it is.
    explicit StreamConsole(Transfer transfer, std::function<void()> reopen = {})
        : transfer_(std::move(transfer)), reopen_(std::move(reopen)) {}
    std::string exchange(std::string_view command) override;
    std::string listing(std::string_view command, std::vector<std::string>& lines) override;
    void resync() override;
    /// Passes over whatever is still to come of older answers, on the transport as it is.
    void sync();

  private:
    /// With `skip_strays`, answers to anything else are passed over rather than refused.
    /// Lines that a command answers before its reply go to `lines`, if it is given.
    std::string ask(std::string_view command, bool skip_strays, std::vector<std::string>* lines = nullptr);
    Transfer transfer_;
    std::function<void()> reopen_;
    std::uint32_t syncs_ = 0;
    std::string pending_;
};
} // namespace bricks::admin
