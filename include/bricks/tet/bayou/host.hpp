#pragma once

#include "bricks/tet/bayou/card.hpp"
#include "bricks/tet/bayou/card_report.hpp"
#include "bricks/tet/bayou/session.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Runs guest classes on a host: one card per visit, executed against the card's own state.
 *
 * A visit loads the card, clears ring entries whose reports the root has committed in this host's history, reports
 * pending entries this host has not reported, runs the class's device adapter and logic for the visit's input, commits
 * the card and only then journals the new event's report in this host's history. See tet/docs/guests.md.
 */
class Host {
  public:
    /// JS arena of one hosted class: guest logic and its device adapter are small. 8 KiB on a 32-bit board.
    static constexpr std::size_t arena_bytes = SessionGame::arena_bytes / 2;
    /// Reports this host remembers, to clear confirmed ring entries and to avoid reporting an event twice itself.
    static constexpr std::size_t remembered_reports = 64;

    /// What a visit did.
    struct Visit {
        enum class Outcome {
            Committed,    ///< The event is on the card, and its report in the journal unless `report` says otherwise.
            NoEvent,      ///< No input, paused, or the device adapter ignored it; confirmations and reports still run.
            Refused,      ///< The event's guard failed or its payload does not fit the card: nothing changed.
            RingFull,     ///< Every ring entry waits for confirmation: the event was not run.
            NotCommitted, ///< The card left before the commit page: its previous state stands, nothing is reported.
            Ambiguous,    ///< The commit page may or may not have landed: not reported; the next host sees which.
            Rejected,     ///< The card cannot be used: see `card`.
            NotHosted,    ///< This host runs no class of the card, or no guest class at all.
        };

        Outcome outcome = Outcome::NotHosted;
        CardStore::Status card = CardStore::Status::Ok;
        std::uint32_t class_id = 0;
        std::uint32_t card_id = 0;
        std::uint32_t number = 0;    ///< Card event number of the committed event.
        bool reported = false;       ///< The committed event's report is in this host's journal.
        std::size_t confirmed = 0;   ///< Ring entries cleared because the root committed their reports.
        std::size_t re_reported = 0; ///< Pending ring entries this host reported for another host.
        CardImage::Slot slot{};      ///< The state the card holds after the visit.

        /// Why the card was refused, for its renderer (`Guest::refused`): the card's status, "NotHosted", or empty.
        std::string_view refused() const {
            if (outcome == Outcome::Rejected)
                return name(card);

            return outcome == Outcome::NotHosted ? "NotHosted" : "";
        }

        /// The card id, once its header was read.
        std::optional<std::uint32_t> id() const {
            if (outcome == Outcome::Rejected || outcome == Outcome::NotHosted)
                return std::nullopt;

            return card_id;
        }
    };

    /// Appends a report to this host's own history; returns its sequence once durable.
    using Submit = std::function<std::optional<std::uint32_t>(const SessionGame::Payload&)>;

    /**
     * Load every guest class that `host_class` (a class index) may host, with its device adapter for `device_type`.
     * @param host Owner id of this host, recorded in the events it executes.
     * @throws std::runtime_error If a class's code disagrees with its card layout, or too many classes are hosted.
     */
    Host(const PackageIndex& index, const PackageCode& code, std::size_t host_class, std::string_view device_type,
         std::uint32_t run, std::uint32_t host, std::size_t arena = arena_bytes)
        : m_run(run), m_host(static_cast<std::uint16_t>(host)) {
        if (host > 0xffff)
            throw std::runtime_error("a host's owner id must fit a ring entry's u16");

        for (std::size_t i = 0; i < index.classes.size(); ++i) {
            const auto& guest = index.classes[i].guest;

            if (!guest || !((guest->hosts >> host_class) & 1))
                continue;

            if (m_classes.size() == device_limits::hosted_classes)
                throw std::runtime_error("host hosts too many guest classes");

            auto game = load_class<SessionGame>(index, code, i, index.adapter_range(i, device_type), arena);

            if (game->state_bytes() > 4 * std::size_t{guest->state_pages} ||
                4 * std::size_t{guest->state_pages} > game->state_bytes() + 3 ||
                game->target_count() != guest->targets || guest->first_page != device_limits::card_first_page)
                throw std::runtime_error("guest class code does not match its card layout");

            m_classes.push_back(
                {.class_id = static_cast<std::uint32_t>(i + 1), .layout = *guest, .game = std::move(game)});
        }
    }

    bool empty() const {
        return m_classes.empty();
    }

    /**
     * Write a fresh card for a new run. Mutable initializers run only here; missing or damaged state on a provisioned
     * card is an error, never a reason to reinitialize.
     */
    CardStore::Status provision(CardSession& card, std::uint32_t class_id, std::uint32_t card_id,
                                CardStore::Commit& result) {
        result = CardStore::Commit::NotCommitted;
        auto* hosted = find(class_id);

        if (!hosted)
            return CardStore::Status::WrongLayout;

        const SetupContext setup{.mac = card_domain(card_id), .run_seed = m_run};
        const CardImage::Slot state{.state = hosted->game->initial(setup),
                                    .targets = hosted->game->initial_targets(setup)};
        return store(card, *hosted).provision(card_id, state, result);
    }

    /**
     * One visit. `input` names the host's hardware event for the card's device adapter; empty, or `active` false, runs
     * no event but still clears confirmed entries and reports pending ones.
     */
    Visit visit(CardSession& card, const std::string& input, DeviceTime time, bool active, const SessionReplica& own,
                const Submit& submit) {
        remember_history(own);

        Visit result;
        const auto class_id = CardStore::header_class(card);
        auto* hosted = find(class_id);

        if (!hosted) {
            if (m_classes.empty() || class_id)
                return result;

            // Report why the card is unusable: unreadable, blank, unsupported or undersized.
            CardImage image;
            result.card = store(card, m_classes[0]).load(image);
            result.outcome = Visit::Outcome::Rejected;
            return result;
        }

        result.class_id = class_id;
        auto store = this->store(card, *hosted);
        CardImage image;
        result.card = store.load(image);

        if (result.card != CardStore::Status::Ok) {
            result.outcome = Visit::Outcome::Rejected;
            return result;
        }

        result.card_id = image.header.card;
        result.slot = image.slot;
        auto next = image.slot;
        clear_confirmed(image, *hosted, own, next, result);
        report_pending(image, next, class_id, submit, result);

        CardImage::Entry entry{};
        std::optional<CardReport> report;
        result.outcome = Visit::Outcome::NoEvent;

        if (active && !input.empty())
            result.outcome = run(*hosted, image, input, time, next, entry, report);

        if (result.outcome == Visit::Outcome::NoEvent || result.outcome == Visit::Outcome::Refused ||
            result.outcome == Visit::Outcome::RingFull) {
            if (next.pending != image.slot.pending)
                commit_slot(store, image, next);

            result.slot = image.slot;
            return result;
        }

        // A ring position freed in this visit still holds a reported entry in the active slot: publish the
        // confirmations first, so no write ever overwrites an entry the active slot references.
        auto position = free_position(*hosted, image.slot.pending | next.pending);

        if (report->recorded && !position && next.pending != image.slot.pending) {
            auto freed = image.slot;
            freed.revision = next.revision;
            freed.pending = next.pending;
            const auto written = commit_slot(store, image, freed);

            if (written != CardStore::Commit::Committed) {
                result.outcome = outcome(written);
                return result;
            }

            next.revision = image.slot.revision + 1;
            position = free_position(*hosted, image.slot.pending | next.pending);
        }

        if (report->recorded && !position) {
            result.outcome = Visit::Outcome::RingFull;
            return result;
        }

        if (report->recorded)
            next.pending |= 1u << *position;

        const auto committed = store.commit(image, next, report->recorded ? &entry : nullptr, position.value_or(0));
        result.outcome = outcome(committed);

        if (committed != CardStore::Commit::Committed)
            return result;

        result.slot = next;
        result.number = report->number;
        result.reported = journal(*report, submit);
        return result;
    }

  private:
    struct Hosted {
        std::uint32_t class_id;
        PackageIndex::Guest layout;
        std::unique_ptr<SessionGame> game;
    };

    CardStore store(CardSession& card, const Hosted& hosted) const {
        return {card, hosted.layout, hosted.class_id, m_run};
    }

    /// A report in this host's history: its sequence tells when the root has committed it.
    struct Remembered {
        std::uint32_t card;
        std::uint32_t number;
        std::uint32_t sequence;
        Origin origin;
    };

    std::uint32_t m_run;
    std::uint16_t m_host;
    std::vector<Hosted> m_classes;
    std::array<Remembered, remembered_reports> m_remembered{};
    std::size_t m_remembered_count = 0;
    bool m_history_read = false;
    Origin m_origin = 1; ///< This host's origin in its own history.

    /// Setup domain of a card for `setup.random`: a locally administered address 02:00 and the card id.
    static std::array<std::uint8_t, 6> card_domain(std::uint32_t card) {
        return {0x02,
                0x00,
                static_cast<std::uint8_t>(card >> 24),
                static_cast<std::uint8_t>(card >> 16),
                static_cast<std::uint8_t>(card >> 8),
                static_cast<std::uint8_t>(card)};
    }

    static Visit::Outcome outcome(CardStore::Commit commit) {
        switch (commit) {
        case CardStore::Commit::Committed:
            return Visit::Outcome::Committed;
        case CardStore::Commit::NotCommitted:
            return Visit::Outcome::NotCommitted;
        case CardStore::Commit::Ambiguous:
            return Visit::Outcome::Ambiguous;
        }

        return Visit::Outcome::Ambiguous;
    }

    Hosted* find(std::uint32_t class_id) {
        for (auto& hosted : m_classes) {
            if (hosted.class_id == class_id)
                return &hosted;
        }

        return nullptr;
    }

    static std::optional<std::size_t> free_position(const Hosted& hosted, std::uint32_t taken) {
        for (std::size_t p = 0; p < hosted.layout.ring; ++p) {
            if (!((taken >> p) & 1))
                return p;
        }

        return std::nullopt;
    }

    /// Commit a slot without an event; on success it becomes the active one.
    static CardStore::Commit commit_slot(CardStore& store, CardImage& image, CardImage::Slot& next) {
        const auto result = store.commit(image, next);

        if (result == CardStore::Commit::Committed) {
            image.active = 1 - image.active;
            image.slot = next;
            next.revision = image.slot.revision + 1;
        }

        return result;
    }

    /// After a reboot, the reports still retained in this host's history; retired ones are committed already.
    void remember_history(const SessionReplica& own) {
        if (m_history_read)
            return;

        m_history_read = true;
        const auto origin = m_origin = own.local_origin();
        const auto last = own.progress().received[origin];

        for (std::uint32_t sequence = 1; sequence <= last; ++sequence) {
            SessionReplica::OperationType operation;

            if (!own.find_operation({.origin = origin, .sequence = sequence}, operation))
                continue;

            if (const auto report = CardReport::decode(operation.payload))
                remember(report->card, report->number, sequence, origin);
        }
    }

    void remember(std::uint32_t card, std::uint32_t number, std::uint32_t sequence, Origin origin) {
        if (m_remembered_count == m_remembered.size()) {
            // Forget the oldest; at worst a pending entry is reported again and the root drops the duplicate.
            std::move(m_remembered.begin() + 1, m_remembered.end(), m_remembered.begin());
            --m_remembered_count;
        }

        m_remembered[m_remembered_count++] = {.card = card, .number = number, .sequence = sequence, .origin = origin};
    }

    const Remembered* remembered(std::uint32_t card, std::uint32_t number) const {
        for (std::size_t i = 0; i < m_remembered_count; ++i) {
            if (m_remembered[i].card == card && m_remembered[i].number == number)
                return &m_remembered[i];
        }

        return nullptr;
    }

    /// Clear ring entries whose reports the root has committed in this host's history.
    void clear_confirmed(const CardImage& image, const Hosted& hosted, const SessionReplica& own, CardImage::Slot& next,
                         Visit& result) const {
        next.revision = image.slot.revision + 1;

        for (std::size_t p = 0; p < hosted.layout.ring; ++p) {
            if (!((image.slot.pending >> p) & 1))
                continue;

            const auto* known = remembered(image.header.card, image.ring[p].number);

            if (known && own.is_committed({.origin = known->origin, .sequence = known->sequence})) {
                next.pending &= ~(1u << p);
                ++result.confirmed;
            }
        }
    }

    /// Report pending entries this host has not reported: their executing host may have lost its report.
    void report_pending(const CardImage& image, const CardImage::Slot& next, std::uint32_t class_id,
                        const Submit& submit, Visit& result) {
        for (std::size_t p = 0; p < 32; ++p) {
            if (!((next.pending >> p) & 1))
                continue;

            const auto& entry = image.ring[p];

            if (remembered(image.header.card, entry.number))
                continue;

            const CardReport report{.class_id = static_cast<std::uint8_t>(class_id),
                                    .host = entry.host,
                                    .card = image.header.card,
                                    .number = entry.number,
                                    .entry = entry.bytes};

            if (journal(report, submit))
                ++result.re_reported;
        }
    }

    bool journal(const CardReport& report, const Submit& submit) {
        const auto payload = report.encode<device_limits::payload_bytes>();

        if (!payload)
            return false;

        const auto sequence = submit(*payload);

        if (!sequence)
            return false;

        remember(report.card, report.number, *sequence, m_origin);
        return true;
    }

    /// Run the device adapter and the class's logic against the card's state; on success `next` and `entry` hold the
    /// result.
    Visit::Outcome run(Hosted& hosted, const CardImage& image, const std::string& input, DeviceTime time,
                       CardImage::Slot& next, CardImage::Entry& entry, std::optional<CardReport>& report) {
        auto& game = *hosted.game;
        const auto& layout = hosted.layout;
        const auto fields = next.state;
        const auto payload = game.input(input, fields, time, m_host);

        if (!payload)
            return Visit::Outcome::NoEvent;

        // The card keeps the code byte and the recorded values, padded with zeros; a payload past them is refused.
        const auto values = std::span(*payload).subspan(2);
        std::array<std::uint8_t, device_limits::card_entry_bytes> bytes{payload->front()};
        const auto kept = std::size_t{layout.entry_bytes} - 1;

        if (std::any_of(values.begin() + static_cast<std::ptrdiff_t>(kept), values.end(),
                        [](std::uint8_t byte) { return byte != 0; }))
            return Visit::Outcome::Refused;

        std::copy_n(values.begin(), kept, bytes.begin() + 1);

        const auto number = next.events + 1;

        if (number == 0 || number > CardStore::max_events)
            return Visit::Outcome::Refused;

        const ExecutionContext context{.id = {.origin = 1, .sequence = number},
                                       .timestamp = number,
                                       .epoch = m_run,
                                       .origin_identity = image.header.card,
                                       .owner_identity = image.header.card};
        const auto app = game.application();

        if (!app.check(fields, *payload, context))
            return Visit::Outcome::Refused;

        auto after = fields;
        app.apply(after, *payload, context);
        auto targets = std::span(next.targets).first(layout.targets);

        if (!contribute(game, app.resolve_stable(*payload), targets))
            return Visit::Outcome::Refused;

        next.state = after;
        next.events = number;
        entry = {.number = number, .host = m_host, .bytes = bytes};
        report = CardReport{.class_id = static_cast<std::uint8_t>(hosted.class_id),
                            .host = m_host,
                            .card = image.header.card,
                            .number = number,
                            .recorded = ((layout.recorded >> (payload->front() - 1)) & 1) != 0,
                            .entry = entry.bytes};
        return Visit::Outcome::Committed;
    }

    /// Apply a stable contribution to the card's monotonic fields; refuse one whose threshold is not met.
    static bool contribute(const SessionGame& game, const std::optional<StableContribution>& stable,
                           std::span<std::uint32_t> targets) {
        if (!stable)
            return false;

        if (stable->authorization == Authorization::None)
            return true;

        if (stable->target >= targets.size())
            return false;

        if (stable->authorization == Authorization::Stable &&
            (stable->threshold >= targets.size() || targets[stable->threshold] < stable->threshold_value))
            return false;

        auto& value = targets[stable->target];

        switch (game.targets()[stable->target]) {
        case Lattice::Flag:
            value = std::max(value, std::min<std::uint32_t>(stable->value, 1));
            return true;
        case Lattice::Maximum:
            value = std::max(value, stable->value);
            return true;
        case Lattice::Counter:
            if (stable->value > 0xffff'ffffu - value)
                return false;

            value += stable->value;
            return true;
        }

        return false;
    }
};

/**
 * @brief The root's view of every card: reports collected from hosts' histories, one per (card, event number).
 *
 * A report carries the card's ring entry as bytes, which the root keeps as they are: only the guest class reads them.
 * Reporting only: nothing here is replayed or merged into any history or card. See tet/docs/guests.md#root-view.
 */
class CardReports {
  public:
    struct Event {
        CardReport report;
        std::uint32_t reporter; ///< Owner id of the first host whose history carried it.
    };

    struct Counts {
        std::size_t reports = 0;    ///< Reports read from histories, duplicates included.
        std::size_t duplicates = 0; ///< Further reports of an event already known, with the same content.
        std::size_t conflicts = 0;  ///< Reports of a known event with other content: a cloned or rolled-back card.
        std::size_t refused = 0;    ///< Reports of a class the reporting host may not host.
    };

    explicit CardReports(const PackageIndex& index) {
        for (const auto& type : index.classes)
            m_guests.push_back(type.guest);
    }

    /// Read the reports `owner`'s history gained since the last scan. `owner_class` is its class index.
    void scan(std::uint32_t owner, std::size_t owner_class, const SessionReplica& history) {
        auto& scanned = m_scanned[owner];

        for (Origin origin = 0; origin < 2; ++origin) {
            for (;;) {
                SessionReplica::OperationType operation;

                if (!history.find_operation({.origin = origin, .sequence = scanned[origin] + 1}, operation))
                    break;

                ++scanned[origin];
                const auto report = CardReport::decode(operation.payload);

                if (report)
                    accept(*report, owner, owner_class);
            }
        }
    }

    /// One card's events in event order.
    std::vector<Event> card(std::uint32_t card) const {
        std::vector<Event> out;

        for (auto it = m_events.lower_bound({card, 0}); it != m_events.end() && it->first.first == card; ++it)
            out.push_back(it->second);

        return out;
    }

    const Counts& counts() const {
        return m_counts;
    }

  private:
    std::vector<std::optional<PackageIndex::Guest>> m_guests; ///< By class index.
    std::map<std::pair<std::uint32_t, std::uint32_t>, Event> m_events;
    std::map<std::uint32_t, std::array<std::uint32_t, 2>> m_scanned;
    Counts m_counts;

    void accept(const CardReport& report, std::uint32_t owner, std::size_t owner_class) {
        ++m_counts.reports;
        const auto index = report.class_id - 1;

        if (index >= m_guests.size() || !m_guests[index] || owner_class >= 32 ||
            !((m_guests[index]->hosts >> owner_class) & 1)) {
            ++m_counts.refused;
            return;
        }

        const auto [it, added] = m_events.try_emplace({report.card, report.number}, Event{.report = report, .reporter = owner});

        if (added)
            return;

        // The executing host travels in the report, so every honest copy is identical.
        if (it->second.report == report)
            ++m_counts.duplicates;
        else
            ++m_counts.conflicts;
    }
};

} // namespace bricks::tet::bayou
