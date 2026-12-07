#pragma once

#include "bricks/tet/bayou/publication_traffic.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/partial/device_views.hpp"
#include "bricks/tet/radio/per_device.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's views of every device in the default mode
 * (tet/docs/neighborhood-interactions.md#the-root-ordering-commit-and-the-two-views): each device's records, admitted
 * in its order by upload number, and its `DeviceViews`.
 *
 * `RootPlay` archives each admitted record in the root's journal as a `D` record (the device's 6-byte id, then the
 * record) before it acknowledges it, and replays the run's `D` records through `replay` at boot, interleaved with its
 * own records, so every record is judged again against the same committed state (D10: no snapshot of the views, no
 * stored verdict). `observe.global` is answered by the singleton's committed value: the root's own state when the
 * root plays it, else that device's should view. Each device's committed global values are published at the number of
 * its newest record admitted (`values`).
 */
class RootViews {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;
    using Verdict = DeviceViews::Verdict;

    static constexpr std::uint8_t record_kind = 'D';

    enum class Result : std::uint8_t { Admitted, Duplicate, Gap, Refused };

    /// What a device class needs: its game, loaded once for every device of it.
    using Load = std::function<std::unique_ptr<Game>(std::size_t class_index)>;
    /// The pauses so far, on the session clock: an event made in one was made by a device that did not hear it.
    using Pauses = std::function<std::vector<DeviceViews::Pause>()>;

    /// One device: its views, the records admitted and how many of its rules got each verdict.
    struct Device {
        DeviceId id = 0;
        std::uint32_t owner = 0; ///< Its publication key: its place among the members plus two.
        std::size_t class_index = 0;
        std::vector<bayou::SetupEntry> row{};
        std::unique_ptr<DeviceViews> views{};
        std::uint32_t admitted = 0;
        std::array<std::uint32_t, 3> verdicts{};
    };

    /**
     * The views of a run whose root plays `root` with state `state`, `own` its class index. Devices of other classes
     * join with `add`.
     */
    RootViews(Game& root, const State& state, std::size_t own, std::uint32_t run, Load load, Pauses pauses,
              std::vector<bayou::SetupEntry> external)
        : m_root(root), m_state(state), m_own(own), m_run(run), m_load(std::move(load)), m_pauses(std::move(pauses)),
          m_external(std::move(external)) {}

    RootViews(const RootViews&) = delete;
    RootViews& operator=(const RootViews&) = delete;

    /// A member of the run that plays a class of its own: its views start at its class's initial state.
    Device& add(DeviceId id, std::uint32_t owner, std::size_t class_index, std::vector<bayou::SetupEntry> row) {
        auto& game = class_game(class_index);
        auto& device = *m_devices.emplace_back(std::make_unique<Device>(
            Device{.id = id, .owner = owner, .class_index = class_index, .row = std::move(row)}));
        std::array<std::uint8_t, 6> mac{};

        for (unsigned byte = 0; byte < 6; ++byte)
            mac[byte] = static_cast<std::uint8_t>(id >> (8 * (5 - byte)));

        device.views = std::make_unique<DeviceViews>(
            game, m_run, id, bayou::SetupContext{.mac = mac, .run_seed = m_run, .row = device.row}, m_external);
        m_index.at(id) = m_devices.size();
        m_values.emplace_back(std::make_unique<Values>(*this, device));
        return device;
    }

    /**
     * Record `number` of device `id`, its next or one already admitted. The next is applied to its views, and must
     * then be archived before it is acknowledged.
     */
    Result admit(DeviceId id, std::uint32_t number, std::span<const std::uint8_t> record) {
        auto* device = find(id);

        if (!device)
            return Result::Refused;

        if (number <= device->admitted)
            return Result::Duplicate;

        if (number != device->admitted + 1)
            return Result::Gap;

        try {
            apply(*device, record);
        } catch (const std::runtime_error&) {
            return Result::Refused;
        }

        return Result::Admitted;
    }

    /// Writes record `record` of device `id` as a `D` record into `out`; nothing if it does not fit.
    static std::optional<std::span<const std::uint8_t>> encode(DeviceId id, std::span<const std::uint8_t> record,
                                                               std::span<std::uint8_t> out) {
        if (out.size() < 1 + device_id_bytes + record.size())
            return std::nullopt;

        out[0] = record_kind;

        for (std::size_t byte = 0; byte < device_id_bytes; ++byte)
            out[1 + byte] = static_cast<std::uint8_t>(id >> (8 * (device_id_bytes - 1 - byte)));

        std::ranges::copy(record, out.begin() + 1 + device_id_bytes);
        return out.first(1 + device_id_bytes + record.size());
    }

    static bool is(std::span<const std::uint8_t> bytes) {
        return bytes.size() > 1 + device_id_bytes && bytes[0] == record_kind;
    }

    /**
     * A `D` record the root's journal holds, at boot.
     * @throws std::runtime_error If it names no device of the run or no longer applies.
     */
    void replay(std::span<const std::uint8_t> bytes) {
        DeviceId id = 0;

        for (std::size_t byte = 0; byte < device_id_bytes; ++byte)
            id = (id << 8) | bytes[1 + byte];

        auto* device = find(id);

        if (!device)
            throw std::runtime_error("an archived record of a device not in the run");

        apply(*device, bytes.subspan(1 + device_id_bytes));
        ++m_replayed;
    }

    const Device* device(DeviceId id) const {
        return const_cast<RootViews*>(this)->find(id);
    }

    std::span<const std::unique_ptr<Device>> devices() const {
        return m_devices;
    }

    /// The published values of the `i`th device added.
    const bayou::PublicationTraffic::Values& values(std::size_t i) const {
        return *m_values[i];
    }

    /// `D` records the last boot replayed.
    std::size_t replayed() const {
        return m_replayed;
    }

    /// The game of class `class_index`, loaded at its first device.
    Game& class_game(std::size_t class_index) {
        auto& game = m_games[class_index];

        if (!game)
            game = m_load(class_index);

        return *game;
    }

  private:
    /// `observe.global` as the root judges it: the singleton's committed values.
    struct Committed final : bayou::Reads {
        const RootViews& views;

        explicit Committed(const RootViews& owner) : views(owner) {}

        std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
            return 0;
        }

        std::uint32_t neighborhood(bayou::Observation, std::uint32_t) const override {
            return 0;
        }

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            const auto class_index = (code >> 16) - 1;

            if (class_index == views.m_own)
                return field(views.m_root, views.m_state, code);

            for (const auto& device : views.m_devices) {
                if (device->class_index == class_index)
                    return field(*views.m_games.at(class_index), device->views->should(), code);
            }

            return std::nullopt;
        }

        static std::optional<std::uint64_t> field(const Game& game, const State& state, std::uint32_t code) {
            for (std::size_t i = 0; i < game.field_count(); ++i) {
                if (game.field(i).code == code)
                    return game.value(state, i);
            }

            return std::nullopt;
        }
    };

    /// A device's committed global values, at the number of its newest record admitted; news when the device's own
    /// writes reach past the revision last published.
    class Values final : public bayou::PublicationTraffic::Values {
      public:
        Values(RootViews& views, const Device& device) : m_views(views), m_device(device) {}

        std::uint32_t revision() const override {
            return m_device.views->sequence() - 1;
        }

        std::uint64_t value(const bayou::PublicationTraffic::Field& field) const override {
            return m_views.class_game(m_device.class_index).value(m_device.views->should(), field.index);
        }

        bool news(std::uint32_t sent) const override {
            return m_device.views->covered() > sent;
        }

      private:
        RootViews& m_views;
        const Device& m_device;
    };

    Game& m_root;
    const State& m_state;
    std::size_t m_own;
    std::uint32_t m_run;
    Load m_load;
    Pauses m_pauses;
    std::vector<bayou::SetupEntry> m_external;
    std::map<std::size_t, std::unique_ptr<Game>> m_games;
    std::vector<std::unique_ptr<Device>> m_devices;
    std::vector<std::unique_ptr<Values>> m_values;
    PerDevice<std::size_t> m_index; ///< Per device, its place in `m_devices` plus one.
    Committed m_committed{*this};
    std::size_t m_replayed = 0;

    Device* find(DeviceId id) {
        if (id == 0 || id > max_device_id)
            return nullptr;

        const auto place = m_index.get(id);
        return place ? m_devices[place - 1].get() : nullptr;
    }

    void apply(Device& device, std::span<const std::uint8_t> record) {
        const auto pauses = class_game(device.class_index).records_creation() && m_pauses
                                ? m_pauses()
                                : std::vector<DeviceViews::Pause>{};

        for (const auto& judged : device.views->admit(record, m_committed, pauses))
            ++device.verdicts[static_cast<std::size_t>(judged.verdict)];

        ++device.admitted;
    }
};

} // namespace bricks::tet::partial
