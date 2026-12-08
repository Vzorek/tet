#pragma once

#include "bricks/tet/bayou/publication_traffic.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/partial/device_views.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/radio/per_device.hpp"
#include "bricks/tet/run_control.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace bricks::tet::partial {

/**
 * @brief A full root's views of every device in the default mode
 * (tet/docs/neighborhood-interactions.md#the-root-ordering-commit-and-the-two-views): each device's records, admitted
 * in its order by upload number, and its `DeviceViews`.
 *
 * `RootPlay` archives each next record as a `DeviceRecord` (`archive`), with the members joined and the timeline's
 * entries at that moment, then applies it (`admit`), live and when boot replays the archive, so every record is judged
 * again against the same committed state and the same pauses (D10: no snapshot of the views, no stored verdict).
 * `observe.global` is answered from the publications: the singleton's committed values, the root's own or that
 * device's should view, among the members joined when the record was admitted. A record that no longer applies marks
 * its device broken: its records are still archived and acknowledged, and no longer judged. Each device's committed
 * global values are published at the number of its newest record admitted (`Values`).
 *
 * A host's `V` record sets the view of the guest it visited, created at its first `V`: both views take the card's state
 * after the event, the highest-numbered event the root has of that card, with no verdict
 * (tet/docs/guests.md#root-view). A malformed `V` marks its host broken. A guest has no published values and sends no
 * records.
 */
class RootViews {
  public:
    using Game = bayou::SessionGame;
    using State = Game::State;
    using Verdict = DeviceViews::Verdict;

    /**
     * What the archive takes per device and hour of play: `full-charging`'s pack measured 13.6 KB of records an hour
     * with merged ticks (54 KB unmerged), plus each record's `D` header. With the package's expected hours, the size a
     * root's journal is checked against when a run loads.
     */
    static constexpr std::size_t archive_bytes_per_hour = 14'000;

    /// Next: admit it. Duplicate: admitted already. Gap: a record before it is missing. Unlisted: no device of the run
    /// yet, so it is retried once the device joins.
    enum class Result : std::uint8_t { Next, Duplicate, Gap, Unlisted };

    /// What a device class needs: its game, loaded once for every device of it.
    using Load = std::function<std::unique_ptr<Game>(std::size_t class_index)>;
    /// The run's timeline as the root holds it now.
    using Timeline = std::function<const tet::Timeline&()>;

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

    /// One device: its views, its published values, the records admitted and how many of its rules got each verdict.
    struct Device {
        DeviceId id = 0;
        std::uint32_t owner = 0; ///< Its publication key: its place among the members plus two; 0 for a guest.
        std::size_t class_index = 0;
        std::unique_ptr<DeviceViews> views{};
        std::unique_ptr<Values> values{}; ///< None for a guest.
        std::uint32_t admitted = 0;       ///< For a guest, the card's event number its views show.
        std::array<std::uint32_t, 3> verdicts{};
        std::string broken{}; ///< Why a record of it no longer applied; its later records are not judged.
    };

    /// The views of a run, read through `publications`, which every device's values join.
    RootViews(std::uint32_t run, Load load, const bayou::PublicationTraffic& publications, Timeline timeline,
              std::vector<bayou::SetupEntry> external)
        : m_run(run), m_load(std::move(load)), m_publications(publications), m_timeline(std::move(timeline)),
          m_external(std::move(external)) {}

    RootViews(const RootViews&) = delete;
    RootViews& operator=(const RootViews&) = delete;

    /// A member of the run that plays a class of its own, with its setup row: its views start at its initial state.
    Device& add(DeviceId id, std::uint32_t owner, std::size_t class_index, std::span<const bayou::SetupEntry> row) {
        auto& game = class_game(class_index);
        auto& device = *m_devices.emplace_back(
            std::make_unique<Device>(Device{.id = id, .owner = owner, .class_index = class_index}));
        auto& views = *(
            device.views = std::make_unique<DeviceViews>(
                game, m_run, id, bayou::SetupContext{.mac = id_bytes(id), .run_seed = m_run, .row = row}, m_external));
        device.values = std::make_unique<Values>(
            game, views.should(), [&views] { return views.sequence() - 1; }, [&views] { return views.covered(); });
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

    /// Device `id`'s next record as the root archives it, with what the root knows now.
    DeviceRecord archive(DeviceId id, std::span<const std::uint8_t> record) const {
        return {.device = id,
                .members = static_cast<std::uint32_t>(m_publications.joined()),
                .timeline = static_cast<std::uint32_t>(m_timeline()._entries.size()),
                .record = record};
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

        bayou::PublicationTraffic::Globals committed(m_publications);
        committed.members = record.members;
        const auto pauses = class_game(found->class_index).records_creation() ? this->pauses(record.timeline)
                                                                              : std::vector<DeviceViews::Pause>{};

        try {
            if (!record.record.empty() && record.record[0] == LocalRecords::visit_kind)
                visited(record.record);
            else
                for (const auto& judged : found->views->admit(record.record, committed, pauses))
                    ++found->verdicts[static_cast<std::size_t>(judged.verdict)];
        } catch (const std::runtime_error& error) {
            found->broken = error.what();
        }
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
    std::uint32_t m_run;
    Load m_load;
    const bayou::PublicationTraffic& m_publications;
    Timeline m_timeline;
    std::vector<bayou::SetupEntry> m_external;
    std::map<std::size_t, std::unique_ptr<Game>> m_games;
    std::vector<std::unique_ptr<Device>> m_devices;
    PerDevice<std::size_t> m_index; ///< Per device, its place in `m_devices` plus one.
    std::uint64_t m_admissions = 0;

    Device* find(DeviceId id) {
        if (id == 0 || id > max_device_id)
            return nullptr;

        const auto place = m_index.get(id);
        return place ? m_devices[place - 1].get() : nullptr;
    }

    /**
     * A host's `V`: the guest's views take the card's state if the event is newer than what they show.
     * @throws std::runtime_error If its state is not its class's size, or it names no class.
     */
    void visited(std::span<const std::uint8_t> record) {
        const auto visit = LocalRecords::visit(record);
        auto& game = class_game(visit.class_index);

        if (visit.state.size() != game.state_bytes())
            throw std::runtime_error("malformed visit record");

        auto* guest = find(visit.card);

        if (!guest) {
            guest = m_devices.emplace_back(std::make_unique<Device>(Device{.id = visit.card, .class_index = visit.class_index}))
                        .get();
            guest->views = std::make_unique<DeviceViews>(game, m_run, visit.card);
            m_index.at(visit.card) = m_devices.size();
        }

        if (visit.class_index != guest->class_index || visit.number <= guest->admitted)
            return;

        State state{};
        std::ranges::copy(visit.state, state.begin());
        guest->views->set(state);
        guest->admitted = visit.number;
    }

    /// The pauses among the timeline's first `entries`, on the session clock: before the first start, and from each
    /// pause to the start after it. An event made in one was made by a device that did not hear it.
    std::vector<DeviceViews::Pause> pauses(std::size_t entries) const {
        std::vector<DeviceViews::Pause> out{{.from = 0, .to = 0xffffffffu}};
        const auto& timeline = m_timeline()._entries;

        for (const auto& entry : std::span(timeline).first(std::min(entries, timeline.size()))) {
            if (!entry.boundary())
                continue;

            const auto at = static_cast<std::uint32_t>(std::min<std::uint64_t>(entry.time, 0xffffffffu));

            if (entry.type == TimelineEntry::start)
                out.back().to = at;
            else
                out.push_back({.from = at, .to = 0xffffffffu});
        }

        return out;
    }
};

} // namespace bricks::tet::partial
