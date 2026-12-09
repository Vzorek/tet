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
    explicit StreamConsole(Transfer transfer) : transfer_(std::move(transfer)) {}
    std::string exchange(std::string_view command) override;

  private:
    Transfer transfer_;
    std::string pending_;
};
} // namespace bricks::admin
