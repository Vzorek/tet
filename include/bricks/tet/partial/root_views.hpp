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
 * (docs/full-root.md): each device's records, admitted in its order by upload
 * number, and its `DeviceView`.
 *
 * `RootPlay` archives each next record as a `DeviceRecord`, then applies it (`admit`), live and when boot replays the
 * archive (D10: no snapshot of the views). Each view is its device's state, since each device is the only writer of its
 * fields. A record that no longer applies marks its device broken: its records are still archived and acknowledged,
 * and no longer applied. Each device's global values are published from its view at the number of its newest record admitted
 * (`Values`).
 *
 * A host's `V` record sets the view of the guest it visited, created at its first `V`: it takes the card's state after
 * the event, the highest-numbered event the root has of that card (docs/full-root.md). A malformed `V` marks
 * its host broken. A guest has no published values and sends no records.
 *
 * Each applied `onEnter` or `onLeave` record and each `V` also goes into `encounters()`, the newest 64, for the
 * organizer's live view (docs/admin-internals.md).
 *
 * A device's `U` rebuilds its view as the device rebuilt its state, from the device's records since its last `U`
 * (`DeviceView::rebuild`; docs/sessions.md#late-entries): live, read again from the root's journal (`history`); at boot,
 * from those kept as they are admitted, for the devices boot named as having one (`keep`), since the journal is not
 * read within a read.
 */
class RootViews {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;

    /**
     * What the archive takes per device and hour of play: `full-charging`'s pack measured 13.6 KB of records an hour
     * with merged ticks (54 KB unmerged), plus each record's `D` header. With the package's expected hours, the size a
     * root's journal is checked against when a session loads.
     */
    static constexpr std::size_t archive_bytes_per_hour = 14'000;

    /// And its `W` records, in a game with shared values: 23 bytes each, one every 30 s.
    static constexpr std::size_t shared_bytes_per_hour = 2'760;

    /// Next: admit it. Duplicate: admitted already. Gap: a record before it is missing. Unlisted: no device of the session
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
        std::uint32_t owner = 0; ///< Its publication key: its admission's place plus two; 0 for a guest.
        std::size_t class_index = 0;
        std::unique_ptr<DeviceView> view{};
        std::unique_ptr<Values> values{}; ///< None for a guest.
        std::uint32_t admitted = 0;       ///< For a guest, the card's event number its view shows.
        shared::WriteNumber written = 0;  ///< The number of its last write to shared values, by these.
        std::string broken{};             ///< Why a record of it no longer applied; its later records are not applied.
    };

    /// Calls `visit` with each record of device `id` archived under owner number `owner`, in order, after its first
    /// `skip`: what a live `U` rebuilds from. Set by the root.
    std::function<void(DeviceId id, std::uint32_t owner, std::uint32_t skip,
                       const std::function<void(std::span<const std::uint8_t>)>& visit)>
        history{};

    /// At boot: the devices whose records to keep in RAM from their last `U` on, as they have a later one.
    void keep(std::vector<DeviceId> devices) {
        m_kept.clear();

        for (const auto id : devices)
            m_kept[id];
    }

    /// The views of a session.
    RootViews(std::uint32_t session, Load load, std::vector<bayou::SetupEntry> external)
        : m_session(session), m_load(std::move(load)), m_external(std::move(external)) {}

    RootViews(const RootViews&) = delete;
    RootViews& operator=(const RootViews&) = delete;

    /**
     * A device the root admitted with a class of its own, with its setup row: its view starts at its initial state. A
     * device admitted again, with another class, starts over in its place.
     */
    Device& add(DeviceId id, std::uint32_t owner, std::size_t class_index, std::span<const bayou::SetupEntry> row) {
        auto& game = class_game(class_index);
        auto added = std::make_unique<Device>(Device{.id = id, .owner = owner, .class_index = class_index});
        auto* known = find(id);
        auto& device = known ? *(m_devices[m_index.at(id) - 1] = std::move(added))
                             : *m_devices.emplace_back(std::move(added));
        auto& view = *(device.view = std::make_unique<DeviceView>(
                           game, m_session, id,
                           bayou::SetupContext{.mac = id_bytes(id), .session_seed = m_session, .row = row}, m_external));
        device.values = std::make_unique<Values>(
            game, view.actual(), [&view] { return view.sequence() - 1; }, [&view] { return view.covered(); });

        if (!known)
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
     * @throws std::runtime_error If it names no device of the session.
     */
    void admit(const DeviceRecord& record) {
        auto* found = find(record.device);

        if (!found)
            throw std::runtime_error("an archived record of a device not in the session");

        ++found->admitted;
        ++m_admissions;

        if (!found->broken.empty())
            return;

        const auto kept = m_kept.find(record.device);

        try {
            if (LateRecord::is(record.record)) {
                rebuild(*found, record, kept == m_kept.end() ? nullptr : &kept->second);
                return;
            }

            if (kept != m_kept.end())
                kept->second.emplace_back(record.record.begin(), record.record.end());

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
    std::uint32_t m_session;
    Load m_load;
    std::vector<bayou::SetupEntry> m_external;
    std::map<std::size_t, std::unique_ptr<Game>> m_games;
    std::vector<std::unique_ptr<Device>> m_devices;
    PerDevice<std::size_t> m_index; ///< Per device, its place in `m_devices` plus one.
    std::uint64_t m_admissions = 0;
    EncounterLog m_encounters;
    std::map<DeviceId, std::vector<std::vector<std::uint8_t>>> m_kept; ///< At boot: records since a device's last `U`.

    /// A device's `U`: its view rebuilt from its records since its last one, `kept` or else read from the journal.
    void rebuild(Device& device, const DeviceRecord& record, std::vector<std::vector<std::uint8_t>>* kept) {
        std::vector<std::vector<std::uint8_t>> read;

        if (!kept) {
            if (!history)
                throw std::runtime_error("a late record with no journal to rebuild from");

            history(device.id, device.owner, device.view->checkpoint(),
                    [&](std::span<const std::uint8_t> bytes) { read.emplace_back(bytes.begin(), bytes.end()); });

            // The `U` itself is archived already.
            if (!read.empty() && LateRecord::is(read.back()))
                read.pop_back();
        }

        const auto& since = kept ? *kept : read;
        std::vector<std::span<const std::uint8_t>> records(since.begin(), since.end());
        device.view->rebuild(records, record.record);
        device.view->checkpointed(device.admitted);

        if (kept)
            kept->clear();
    }

    /// Logs an applied record that is an encounter: an `onEnter` or `onLeave` event, whose first value is the
    /// neighbor's 6-byte id, little endian, or a visit, the card meeting its host. Notes what it wrote.
    void met(Device& device, const DeviceRecord& record) {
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
        device.written = std::max(device.written, event.write.value_or(0));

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
            guest->view = std::make_unique<DeviceView>(game, m_session, visit.card, state);
            m_index.at(visit.card) = m_devices.size();
        }

        if (visit.class_index != guest->class_index || visit.number <= guest->admitted)
            return;

        guest->view->set(state);
        guest->admitted = visit.number;
    }
};

} // namespace bricks::tet::partial
