#pragma once

#include "bricks/disnet/network.hpp"
#include "bricks/schwi/ns3_radio.hpp"

#include <filesystem>
#include <memory>

namespace tet_eval_radio {

// Own this before constructing the simulation. All times are absolute Schwi time in ms.
class RadioObserver {
  public:
    RadioObserver(std::size_t count, std::uint64_t radio_run, const std::filesystem::path& out, bool enabled = true);
    ~RadioObserver();
    RadioObserver(const RadioObserver&) = delete;
    auto factory() -> std::function<std::unique_ptr<bricks::schwi::RadioBackend>()>;
    void attach_phy();
    void deliver(double sim_ms, std::size_t device, const bricks::disnet::mesh::Received& message);
    void write(std::uint64_t end_ms);

  private:
    struct Impl;
    std::unique_ptr<Impl> p;
};

} // namespace tet_eval_radio
