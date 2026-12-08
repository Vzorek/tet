#pragma once

#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/device_id.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's game invariants (tet/docs/neighborhood-interactions.md#game-invariants): the package's invariant
 * code, run in a JS machine of its own over snapshots of every device's state. Warnings only: it refuses nothing.
 *
 * The code registers the invariants' names and one check function (`register`), which the root calls once per view. A
 * check reads its snapshot through `rows(view)`: rows `[class index, device id, value 0, value 1, ...]`, built only
 * when asked, so the devices' initial states are built only for a `conserved` check.
 */
class Invariants {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /// Twice a class's arena: a snapshot holds every device's values twice, as rows and as named objects.
    static constexpr std::size_t arena_bytes = Game::arena_bytes * 2;

    /// The values a snapshot holds: as the devices show them, with their global fields as committed, or at the start.
    enum class View : std::uint8_t { Actual, Committed, Start };

    /// One device in a snapshot: its class's game and its state in each view.
    struct Device {
        std::size_t class_index = 0;
        DeviceId id = 0;
        const Game* game = nullptr;
        const State* actual = nullptr;
        const State* committed = nullptr; ///< Its global fields, as committed; its others mean nothing.
        const State* start = nullptr;
    };

    /// An invariant that does not hold in a view; for one of a class, the devices whose state breaks it.
    struct Violation {
        std::string name;
        View view = View::Actual;
        std::vector<DeviceId> devices{};

        bool operator==(const Violation&) const = default;
    };

    /// @throws std::runtime_error If the code throws, or registers no invariants.
    explicit Invariants(const std::string& code, std::size_t memory_limit = arena_bytes) {
        m_machine.setMemoryLimit(memory_limit);
        m_machine.initialize();
        m_machine.setWatchdogTimeout(std::chrono::milliseconds(100));
        m_machine.setWatchdogHandler([] { return true; });
        m_machine.newModule("tet-invariants", [this](jac::Module& module) { install(module); });
        m_machine.eval(code, "invariants.js");

        if (!m_check)
            throw std::runtime_error("the invariants registered no check");
    }

    Invariants(const Invariants&) = delete;
    Invariants& operator=(const Invariants&) = delete;

    /**
     * The invariants that do not hold over `devices`, as they show their state and as committed.
     * @throws std::runtime_error If the check itself fails: out of memory or time.
     */
    std::vector<Violation> check(std::span<const Device> devices) {
        std::vector<Violation> out;
        m_devices = devices;

        for (const auto view : {View::Actual, View::Committed}) {
            const auto failed = m_check->call<jac::Array>(static_cast<double>(view));

            for (std::uint32_t i = 0; i < failed.length(); ++i) {
                const auto entry = failed.get<jac::Array>(i);
                const auto index = entry.get<std::uint32_t>(0);
                Violation violation{.name = index < m_names.size() ? m_names[index] : "?", .view = view};

                for (std::uint32_t j = 1; j < entry.length(); ++j)
                    violation.devices.push_back(static_cast<DeviceId>(entry.get<double>(j)));

                out.push_back(std::move(violation));
            }
        }

        m_devices = {};
        return out;
    }

    std::span<const std::string> names() const {
        return m_names;
    }

  private:
    jac::MachineBase m_machine;
    std::optional<jac::Function> m_check;
    std::vector<std::string> m_names;
    std::span<const Device> m_devices{}; ///< The snapshot, while a check runs.

    void install(jac::Module& module) {
        jac::FunctionFactory ff(m_machine.context());
        module.addExport("register", ff.newFunction([this](jac::Array names, jac::Function check) {
            if (m_check)
                throw std::runtime_error("the invariants register once");

            for (std::uint32_t i = 0; i < names.length(); ++i)
                m_names.push_back(names.get<std::string>(i));

            m_check = std::move(check);
        }));
        module.addExport("rows", ff.newFunction([this](double view) {
            return jac::Value::fromJSON(m_machine.context(), rows(static_cast<View>(view)));
        }));
    }

    /// The snapshot's rows in `view`, as JSON: every scalar field, a global one from the view's state.
    std::string rows(View view) const {
        std::string out = "[";

        for (const auto& device : m_devices) {
            const auto& game = *device.game;
            const auto& state = view == View::Start ? *device.start : *device.actual;
            out += (out.size() > 1 ? ",[" : "[") + std::to_string(device.class_index) + "," + std::to_string(device.id);

            for (std::size_t i = 0; i < game.field_count(); ++i) {
                const auto global = view == View::Committed && game.field(i).scope == bayou::FieldScope::Global;
                out += "," + std::to_string(game.value(global ? *device.committed : state, i));
            }

            out += "]";
        }

        return out + "]";
    }
};

} // namespace bricks::tet::partial
