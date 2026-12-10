#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/encounter_log.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/radio/per_device.hpp"
#include "bricks/tet/radio/publication_traffic.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's views of every device in the default mode
 * (tet/docs/commitment-engine.md#the-engine-on-the-root): each device's records, admitted in its order by upload
 * number, and its `DeviceView`.
 *
 * `RootPlay` archives each next record as a `DeviceRecord`, then applies it (`admit`), live and when boot replays the
 * archive (D10: no snapshot of the views). Each device's actual view is its state, since each device is the only
 * writer of its fields; its should view judges the record again (`Committed`): `observe.global` answered by the
 * values the root publishes, an environment counter by its total over the views, the root's own class and its start
 * value, and an event made while the run was paused left out, by the root's timeline. A restart that replays the
 * archive in the same order judges it the same; it only advises (`drift`). A record that no longer applies marks its device broken: its records are still archived and
 * acknowledged, and no longer applied. Each device's global values are published from its actual view at the number
 * of its newest record admitted (`Values`).
 *
 * A host's `V` record sets the view of the guest it visited, created at its first `V`: it takes the card's state after
 * the event, the highest-numbered event the root has of that card (tet/docs/guests.md#root-view). A malformed `V` marks
 * its host broken. A guest has no published values and sends no records.
 *
 * Each applied `onEnter` or `onLeave` record and each `V` also goes into `encounters()`, the newest 64, for the
 * organizer's live view (admin/docs/live-view.md#where-encounters-come-from).
 */
class RootViews {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /**
     * What the archive takes per device and hour of play: `full-charging`'s pack measured 13.6 KB of records an hour
     * with merged ticks (54 KB unmerged), plus each record's `D` header. With the package's expected hours, the size a
     * root's journal is checked against when a run loads.
     */
    static constexpr std::size_t archive_bytes_per_hour = 14'000;

    /// And its `W` records, in a game with shared values: 21 bytes each, one every 30 s.
    static constexpr std::size_t shared_bytes_per_hour = 2'520;

    /// Next: admit it. Duplicate: admitted already. Gap: a record before it is missing. Unlisted: no device of the run
    /// yet, so it is retried once the device joins.
    enum class Result : std::uint8_t { Next, Duplicate, Gap, Unlisted };

    /// What a device class needs: its game, loaded once for every device of it.
    using Load = std::function<std::unique_ptr<Game>(std::size_t class_index)>;

    /// Global values as the root publishes them: `state`'s at `revision()`; news while `covered()` passes the revision
    /// sent.
    class Values final : public bayou::PublicationTraffic::Values {
      public:
        using Count = std::function<std::uint32_t()>;

        Values(const Game& game, const State& state, Count revision, Count covered = {})
            : m_game(game), m_state(state), m_revision(std::move(revision)), m_covered(std::move(covered)) {}

        std::uint32_t revision() const override {
            return m_revision();
        }

        std::uint64_t value(const bayou::PublicationTraffic::Field& field) const override {
            return m_game.value(m_state, field.index);
        }

        bool news(std::uint32_t sent) const override {
            return m_covered && m_covered() > sent;
        }

      private:
        const Game& m_game;
        const State& m_state;
        Count m_revision;
        Count m_covered;
    };

    /// One device: its view, its published values and the records admitted.
    struct Device {
        DeviceId id = 0;
        std::uint32_t owner = 0; ///< Its publication key: its place among the members plus two; 0 for a guest.
        std::size_t class_index = 0;
        std::unique_ptr<DeviceView> view{};
        std::unique_ptr<Values> values{}; ///< None for a guest.
        std::uint32_t admitted = 0;       ///< For a guest, the card's event number its view shows.
        std::string broken{};             ///< Why a record of it no longer applied; its later records are not applied.
    };

    /// One value where a device's should view differs from its actual view: its index (`Game::value`) and both values.
    struct Drift {
        std::size_t index = 0;
        std::uint64_t actual = 0;
        std::uint64_t should = 0;

        bool operator==(const Drift&) const = default;
    };

    /// What the should views read besides the views: the root's own class, its index and state, and whether the run
    /// was running at a session clock time.
    struct Root {
        const Game* game = nullptr;
        std::size_t class_index = 0;
        const State* state = nullptr;
        std::function<bool(std::uint32_t session)> running{};
    };

    /// The views of a run.
    RootViews(std::uint32_t run, Load load, std::vector<bayou::SetupEntry> external, Root root)
        : m_run(run), m_load(std::move(load)), m_external(std::move(external)), m_committed(*this),
          m_root(std::move(root)) {}

    RootViews(const RootViews&) = delete;
    RootViews& operator=(const RootViews&) = delete;

    /// A member of the run that plays a class of its own, with its setup row: its view starts at its initial state.
    Device& add(DeviceId id, std::uint32_t owner, std::size_t class_index, std::span<const bayou::SetupEntry> row) {
        auto& game = class_game(class_index);
        auto& device = *m_devices.emplace_back(
            std::make_unique<Device>(Device{.id = id, .owner = owner, .class_index = class_index}));
        auto& view = *(device.view = std::make_unique<DeviceView>(
                           game, m_run, id, m_committed,
                           bayou::SetupContext{.mac = id_bytes(id), .run_seed = m_run, .row = row}, m_external));
        device.values = std::make_unique<Values>(
            game, view.actual(), [&view] { return view.sequence() - 1; }, [&view] { return view.covered(); });
        m_index.at(id) = m_devices.size();
        return device;
    }

    /// Where record `number` of device `id` stands.
    Result check(DeviceId id, std::uint32_t number) const {
        const auto* found = device(id);

        if (!found)
            return Result::Unlisted;

        if (number <= found->admitted)
            return Result::Duplicate;

        return number == found->admitted + 1 ? Result::Next : Result::Gap;
    }

    /**
     * Applies an archived record, live once it is durable and when boot replays the archive.
     * @throws std::runtime_error If it names no device of the run.
     */
    void admit(const DeviceRecord& record) {
        auto* found = find(record.device);

        if (!found)
            throw std::runtime_error("an archived record of a device not in the run");

        ++found->admitted;
        ++m_admissions;

        if (!found->broken.empty())
            return;

        try {
            if (!record.record.empty() && record.record[0] == LocalRecords::visit_kind)
                visited(record.record);
            else
                found->view->admit(record.record);

            met(*found, record);
        } catch (const std::runtime_error& error) {
            found->broken = error.what();
        }
    }

    /// The latest encounters among the records admitted, for the organizer's map.
    const EncounterLog& encounters() const {
        return m_encounters;
    }

    /// The game of class `class_index` if a device of it was added, else null: what the console reads views with.
    const Game* loaded(std::size_t class_index) const {
        const auto found = m_games.find(class_index);
        return found == m_games.end() ? nullptr : found->second.get();
    }

    const Device* device(DeviceId id) const {
        return const_cast<RootViews*>(this)->find(id);
    }

    std::span<const std::unique_ptr<Device>> devices() const {
        return m_devices;
    }

    /// Where `device`'s should view differs from its actual view, by value index.
    std::vector<Drift> drift(const Device& device) {
        const auto& game = class_game(device.class_index);
        std::vector<Drift> out;

        for (std::size_t i = 0; i < game.field_count() + game.component_count(); ++i) {
            const auto actual = game.value(device.view->actual(), i);
            const auto should = game.value(device.view->should(), i);

            if (actual != should)
                out.push_back({.index = i, .actual = actual, .should = should});
        }

        return out;
    }

    /// Records admitted in all, live and replayed: what changed since the invariants were last checked.
    std::uint64_t admissions() const {
        return m_admissions;
    }

    /// The game of class `class_index`, loaded at its first device.
    Game& class_game(std::size_t class_index) {
        auto& game = m_games[class_index];

        if (!game)
            game = m_load(class_index);

        return *game;
    }

  private:
    std::uint32_t m_run;
    Load m_load;
    /**
     * What the should views read as committed when a record is admitted. A singleton's global value
     * is the root's own class's, or that of the first device of its class with a record admitted, never one whose views
     * only joined, so that a restart, whose roster is whole before the archive replays, reads the same. An environment counter
     * (GCounter, KeyedCounter) is the total of its components in every device's actual view, the root's own state and
     * its start value. A Flag or a Max keeps the record's fact.
     */
    class Committed final : public Replay::Committed {
      public:
        explicit Committed(const RootViews& views) : m_views(views) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            return m_views.environment(code, slot).value_or(Recorded::lvar(code, slot));
        }

        std::optional<std::uint64_t> global(std::uint32_t code) const override {
            return m_views.global(code);
        }

        bool running(std::uint32_t session) const override {
            return !m_views.m_root.running || m_views.m_root.running(session);
        }

      private:
        const RootViews& m_views;
    };

    std::vector<bayou::SetupEntry> m_external;
    Committed m_committed;
    Root m_root;
    std::map<std::size_t, std::unique_ptr<Game>> m_games;
    std::vector<std::unique_ptr<Device>> m_devices;
    PerDevice<std::size_t> m_index; ///< Per device, its place in `m_devices` plus one.
    std::uint64_t m_admissions = 0;
    EncounterLog m_encounters;

    /// Logs an applied record that is an encounter: an `onEnter` or `onLeave` event, whose first value is the
    /// neighbor's 6-byte id, little endian, or a visit, the card meeting its host.
    void met(const Device& device, const DeviceRecord& record) {
        if (record.record.empty())
            return;

        if (record.record[0] == LocalRecords::visit_kind) {
            m_encounters.add(LocalRecords::visit(record.record).card, device.id, EncounterLog::Kind::Visit, 0);
            return;
        }

        if (record.record[0] != LocalRecords::event_kind)
            return;

        const auto& game = class_game(device.class_index);
        const auto event = LocalRecords::event(record.record, game);

        for (const auto& trigger : game.triggers()) {
            if (trigger.code != event.code || event.values.size() < device_id_bytes)
                continue;

            DeviceId neighbor = 0;

            for (std::size_t byte = 0; byte < device_id_bytes; ++byte)
                neighbor |= DeviceId{event.values[byte]} << (8 * byte);

            m_encounters.add(device.id, neighbor,
                             trigger.kind == Game::Encounter::Enter ? EncounterLog::Kind::Enter
                                                                    : EncounterLog::Kind::Leave,
                             event.made);
            return;
        }
    }

    /// Global field `code` of a singleton class as committed: see `Committed`.
    std::optional<std::uint64_t> global(std::uint32_t code) const {
        const auto class_index = (code >> 16) - 1;
        const auto value = [&](const Game& game, const State& state) -> std::optional<std::uint64_t> {
            for (std::size_t i = 0; i < game.field_count(); ++i) {
                if (game.field(i).code == code && game.field(i).scope == bayou::FieldScope::Global)
                    return game.value(state, i);
            }

            return std::nullopt;
        };

        if (m_root.game && m_root.class_index == class_index)
            return value(*m_root.game, *m_root.state);

        for (const auto& device : m_devices) {
            if (device->class_index == class_index && device->owner != 0 && device->admitted > 0)
                return value(*m_games.at(class_index), device->view->actual());
        }

        return std::nullopt;
    }

    /// The committed total of environment counter `code` at `slot`, or nothing if it is no environment counter.
    std::optional<std::uint32_t> environment(std::uint32_t code, std::uint32_t slot) const {
        const auto counter = [&](const Game& game) {
            for (std::size_t i = 0; i < game.target_count(); ++i) {
                const auto lvar = game.lvar_description(i);

                if (lvar.field.code == code)
                    return lvar.field.scope == bayou::FieldScope::Environment &&
                           (lvar.kind == bayou::LvarKind::Counter || lvar.kind == bayou::LvarKind::Keyed);
            }

            return false;
        };
        const auto component = [&](const Game& game, const State& state) {
            for (std::size_t i = 0; i < game.component_count(); ++i) {
                if (game.component(i).code == code && game.component(i).slot == slot)
                    return game.value(state, game.field_count() + i);
            }

            return std::uint64_t{0};
        };

        if (std::ranges::none_of(m_games, [&](const auto& loaded) { return counter(*loaded.second); }))
            return std::nullopt;

        std::uint64_t total = m_root.game ? component(*m_root.game, *m_root.state) : 0;

        for (const auto& start : m_external)
            total += start.key == code && slot == 0 ? start.value : 0;

        for (const auto& device : m_devices)
            total += component(*m_games.at(device->class_index), device->view->actual());

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(total, 0xffffffffu));
    }

    Device* find(DeviceId id) {
        if (id == 0 || id > max_device_id)
            return nullptr;

        const auto place = m_index.get(id);
        return place ? m_devices[place - 1].get() : nullptr;
    }

    /**
     * A host's `V`: the guest's view takes the card's state if the event is newer than what it shows.
     * @throws std::runtime_error If its state is not its class's size, or it names no class.
     */
    void visited(std::span<const std::uint8_t> record) {
        const auto visit = LocalRecords::visit(record);
        auto& game = class_game(visit.class_index);

        if (visit.state.size() != game.state_bytes())
            throw std::runtime_error("malformed visit record");

        State state{};
        std::ranges::copy(visit.state, state.begin());
        auto* guest = find(visit.card);

        if (!guest) {
            guest = m_devices.emplace_back(std::make_unique<Device>(Device{.id = visit.card, .class_index = visit.class_index}))
                        .get();
            guest->view = std::make_unique<DeviceView>(game, m_run, visit.card, m_committed, state);
            m_index.at(visit.card) = m_devices.size();
        }

        if (visit.class_index != guest->class_index || visit.number <= guest->admitted)
            return;

        guest->view->set(state);
        guest->admitted = visit.number;
    }
};

} // namespace bricks::tet::partial
