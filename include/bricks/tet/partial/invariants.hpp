#pragma once

#include "bricks/tet/device_id.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/shared/values.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's game invariants (tet/docs/neighborhood-interactions.md#game-invariants): the package's bundle,
 * run in a JS machine of its own over a snapshot of every device's state. Warnings only: it refuses nothing.
 *
 * The bundle evaluates to `{names, shared, classes, check}`: the invariants' names, the shared values' by slot, each class's `{name, fields}` with its
 * number and device id fields as `[field name, value index, ...]`, and `check(game, start)`. `game` holds every device by class name as
 * `{id, state}`; `start(class index, value index)`, which only a `conserved` check calls, is that field's total in
 * the devices' initial states. The check returns the failures, each `[invariant, threw, device
 * ids...]`.
 */
class Invariants {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Twice a class's arena, 48 KiB on the MCU. With full-invariants on the host, 200 devices of 8 fields need 10,976
    /// of its 12,288 words (`invariants_at_scale`); past about 220 the check runs out of memory and is warned of.
    static constexpr std::size_t arena_bytes = Game::arena_bytes * 2;

    /// One device in a snapshot: its class's game and its state.
    struct Device {
        std::size_t class_index = 0;
        DeviceId id = 0;
        const Game* game = nullptr;
        const State* state = nullptr;
        std::span<const shared::Value> shared{}; ///< The root's own: the shared values, more fields of its state.
    };

    /// A device's initial state in the run, for `conserved`.
    using Start = std::function<State(const Device&)>;

    /// An invariant that does not hold, or threw; for one of a class, the devices it does so for.
    struct Violation {
        std::string name;
        bool threw = false;
        std::vector<DeviceId> devices{};

        bool operator==(const Violation&) const = default;
    };

    /// @throws std::runtime_error If the bundle throws or is not `{names, shared, classes, check}`.
    Invariants(const std::string& code, Start start, std::size_t memory_limit = arena_bytes)
        : m_start(std::move(start)) {
        m_machine.setMemoryLimit(memory_limit);
        m_machine.initialize();
        m_machine.setWatchdogTimeout(std::chrono::milliseconds(100));
        m_machine.setWatchdogHandler([] { return true; });

        const auto bundle = m_machine.eval(code, "invariants.js").to<jac::Object>();
        const auto names = bundle.get<jac::Array>("names");
        const auto shared = bundle.get<jac::Array>("shared");
        const auto classes = bundle.get<jac::Array>("classes");

        for (std::uint32_t i = 0; i < names.length(); ++i)
            m_names.push_back(names.get<std::string>(i));

        for (std::uint32_t i = 0; i < shared.length(); ++i)
            m_shared.push_back(shared.get<std::string>(i));

        for (std::uint32_t i = 0; i < classes.length(); ++i) {
            const auto type = classes.get<jac::Object>(i);
            const auto fields = type.get<jac::Array>("fields");
            auto& out = m_classes.emplace_back(Class{.name = type.get<std::string>("name")});

            for (std::uint32_t j = 0; j + 1 < fields.length(); j += 2)
                out.fields.emplace_back(fields.get<std::string>(j), fields.get<std::uint32_t>(j + 1));
        }

        m_check = bundle.get<jac::Function>("check");
        m_starts =
            jac::FunctionFactory(m_machine.context()).newFunction([this](std::uint32_t type, std::uint32_t index) {
                double out = 0;

                for (const auto& device : m_devices)
                    out += device.class_index == type ? static_cast<double>(device.game->value(m_start(device), index))
                                                      : 0;

                return out;
            });
    }

    Invariants(const Invariants&) = delete;
    Invariants& operator=(const Invariants&) = delete;

    /**
     * The invariants that do not hold over `devices`, or threw.
     * @throws std::runtime_error If the check itself fails: out of memory or time.
     */
    std::vector<Violation> check(std::span<const Device> devices) {
        m_devices = devices;
        m_machine.resetWatchdog();
        const auto failed = m_check->call<jac::Array>(snapshot(), *m_starts);
        std::vector<Violation> out;

        for (std::uint32_t i = 0; i < failed.length(); ++i) {
            const auto entry = failed.get<jac::Array>(i);
            const auto index = entry.get<std::uint32_t>(0);
            auto& violation = out.emplace_back(
                Violation{.name = index < m_names.size() ? m_names[index] : "?", .threw = entry.get<bool>(1)});

            for (std::uint32_t j = 2; j < entry.length(); ++j)
                violation.devices.push_back(static_cast<DeviceId>(entry.get<double>(j)));
        }

        return out;
    }

    /// A violation as the organizer reads it, naming at most 8 devices.
    static std::string describe(const Violation& violation) {
        constexpr std::size_t named = 8;
        auto out = "invariant \"" + violation.name + (violation.threw ? "\" threw" : "\" does not hold");

        for (std::size_t i = 0; i < std::min(named, violation.devices.size()); ++i) {
            std::array<char, 13> id{};
            std::snprintf(id.data(), id.size(), "%012llx", static_cast<unsigned long long>(violation.devices[i]));
            out += (i ? ", " : ": device ") + std::string(id.data());
        }

        if (violation.devices.size() > named)
            out += " and " + std::to_string(violation.devices.size() - named) + " more";

        return out;
    }

  private:
    /// A class as the bundle reads it: its name, and its fields by name with their value indices.
    struct Class {
        std::string name;
        std::vector<std::pair<std::string, std::uint32_t>> fields{};
    };

    jac::MachineBase m_machine;
    Start m_start;
    std::vector<std::string> m_names;
    std::vector<std::string> m_shared;
    std::vector<Class> m_classes;
    std::optional<jac::Function> m_check;
    std::optional<jac::Function> m_starts; ///< `start`, as the check takes it.
    std::span<const Device> m_devices{};   ///< The snapshot, while a check runs.

    /// Every device by class name as `{id, state}`.
    jac::Object snapshot() const {
        const auto context = m_machine.context();
        auto out = jac::Object::create(context);
        std::vector<jac::Array> lists;

        for (const auto& type : m_classes)
            out.set(type.name, lists.emplace_back(jac::Array::create(context)));

        for (const auto& device : m_devices) {
            auto values = jac::Object::create(context);
            auto entry = jac::Object::create(context);

            for (const auto& [name, index] : m_classes.at(device.class_index).fields)
                values.set(name, device.game->value(*device.state, index));

            for (std::size_t i = 0; i < std::min(device.shared.size(), m_shared.size()); ++i)
                values.set(m_shared[i], device.shared[i].value);

            entry.set("id", device.id);
            entry.set("state", values);
            lists.at(device.class_index).invoke<void>("push", entry);
        }

        return out;
    }
};

} // namespace bricks::tet::partial
