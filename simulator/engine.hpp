#pragma once

#include "bricks/schwi.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet::simulator {

using Values = std::vector<std::pair<std::string, std::uint32_t>>;

struct DeviceConfig {
    std::uint64_t mac = 0;
    std::string name;
    std::string class_name; ///< The class it declares.
    std::string device_type = "generic";
    double x = 0;
    double y = 0;
    Values values; ///< Its setup values, in a row of its MAC.
    bool on = true; ///< Switched on from the start.
};

struct Scenario {
    std::uint32_t seed = 1;
    double range = 15; ///< Metres the radio reaches, if `near` is 0.
    double touch = 0;  ///< Metres at which devices are at a game's `touch`...
    double near = 0;   ///< ...and `near`. If not 0, the radio reaches everyone.
    std::uint32_t poll_ms = 20;
    std::uint32_t delivery_delay_ms = 2;
    std::vector<DeviceConfig> devices;
    Values values; ///< The game's setup values.
    bool session = true; ///< Has a paused session from the start; else the console makes one.
    bool record = true; ///< Keeps schwi's log and trace, which grow without end, and shows them and state bytes in the frame.
};

/// A whole game: real `tet::Node`s over schwi. Device zero is the root.
class Engine {
  public:
    Engine(std::vector<std::uint8_t> package, Scenario scenario);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void advance_to(double ms);

    /// Switches a device on or off; whoever carries it stops walking. It keeps its flash, so it comes back to its session.
    void power(std::size_t device, bool on);

    /// The hardware posts `input`; whether it became an event.
    bool dispatch(std::size_t device, const std::string& input);

    /// A physical reading changes.
    void reading(std::size_t device, const std::string& name, std::int32_t value);

    void move(std::size_t device, double x, double y);

    /// Walks among objectives. `on_objective_reached` and the movement's strategy run while time advances, so they may
    /// not call the engine.
    void start_objective_movement(std::size_t device, schwi::ObjectiveMovement movement,
                                  std::function<void(std::size_t objective)> on_objective_reached);

    /// Somebody else moves the device (`move`) until it is given back; then its movement goes on from there.
    void take_over(std::size_t device, bool taken);

    void command(const std::string& name);

    /// The root's answer to a console line, as its firmware gives it.
    std::string console(const std::string& line);

    std::string read_frame() const;
    std::string export_trace() const;
    static std::vector<std::uint8_t> decode_hex(const std::string& hex);
    static std::string inspect_package(const std::vector<std::uint8_t>& package);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bricks::tet::simulator
