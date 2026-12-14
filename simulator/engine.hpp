#pragma once

#include "bricks/schwi.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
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
    Values values; ///< Its setup values, in a row of its MAC, or of its persistent name if it has one.
    bool on = true; ///< Switched on from the start.
    std::string identifier; ///< Its persistent name (docs/console.md); empty: none.
    bool device = true; ///< False: a player who carries no device, only cards. It walks, but has no node and no radio.
};

/// An NFC card, a guest (docs/cards.md): its state lives on the card, and it acts only while held to a host.
struct CardConfig {
    std::string name;
    std::size_t pages = 135;  ///< The tag's model by its pages: 45 an NTAG213, 135 an NTAG215, 231 an NTAG216.
    std::uint8_t colour = 0;  ///< Written on the card's persistent page with `marking`; 0 and 0: nothing written.
    std::uint16_t marking = 0;
    std::string class_name;   ///< Its setup row's class; empty: no row, it becomes what its host provisions.
    Values values;            ///< Its setup row's values.
    std::optional<std::size_t> carrier; ///< The device of the player who carries it; none: a loose card.
};

/// What holding a card to a host did: the visit's outcome, whether the card's event applied, and why it was refused.
struct Presented {
    std::string outcome; ///< `Committed`, `NoEvent`, `NotCommitted`, `Ambiguous`, `Rejected` or `NotHosted`.
    bool applied = false;
    std::string refused;
};

struct Scenario {
    std::uint32_t seed = 1;
    double range = 15; ///< Metres the radio reaches, if `near` is 0.
    double touch = 0;  ///< Metres at which devices are at a game's `touch`...
    double near = 0;   ///< ...and `near`. If not 0, the radio reaches everyone.
    std::uint32_t poll_ms = 20;
    std::uint32_t delivery_delay_ms = 2;
    std::uint32_t tick_ms = 0; ///< Every device's hardware posts the input `tick` this often, as an rg_box does; 0: never.
    std::vector<DeviceConfig> devices;
    std::vector<CardConfig> cards;
    Values values; ///< The game's setup values.
    /// Lists of names for the game's `setup.names`, by name; a list it does not give is the fewest the game takes, numbered.
    std::vector<std::pair<std::string, std::vector<std::string>>> names;
    bool session = true; ///< Has a paused session from the start; else the console makes one.
    bool record = true; ///< Shows state bytes in the frame.
    bool trace = true;  ///< Keeps schwi's log and trace in memory, which grow without end, for the frame and `export_trace`.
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

    /**
     * @brief Card `card` is held to `device`, a host with a reader, and stays there until `withdraw`: one visit of it
     * with `input`, through the host's `Node::visit`, as on its firmware. Held there already, it is visited again.
     * Another card on that reader is taken away first, and so is this card from another reader.
     */
    Presented present(std::size_t card, std::size_t device, const std::string& input);

    /// Card `card` is taken away from the reader it lies on, if any: the visit ends, and its host's `onLeave` runs.
    void withdraw(std::size_t card);

    /**
     * The organizer's command at the root: `create`, `start`, `pause`, `start +<s>` or `pause +<s>`, scheduled that
     * many seconds after now on the session clock, `cancel <n>` of the scheduled entry numbered `n`, or `next`, the schedule's
     * next prepared step now, as the console takes them (docs/console.md). Returns a scheduled entry's number in the
     * timeline, or the step `next` did, else 0.
     */
    std::size_t command(const std::string& line);

    /// The root's answer to a console line, as its firmware gives it.
    std::string console(const std::string& line);

    std::string read_frame() const;
    /// How often each rule and arm applied since the engine began, on every device and card, as JSON
    /// `[[class, handler, count],...]`: a class's code and the handler's line `event` of the names table (docs/compiler.md).
    std::string coverage() const;
    std::string export_trace() const;
    static std::vector<std::uint8_t> decode_hex(const std::string& hex);
    static std::string inspect_package(const std::vector<std::uint8_t>& package);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bricks::tet::simulator
