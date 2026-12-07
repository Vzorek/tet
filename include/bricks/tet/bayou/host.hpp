#pragma once

#include "bricks/tet/bayou/card.hpp"
#include "bricks/tet/bayou/card_report.hpp"
#include "bricks/tet/bayou/session.hpp"
#include "bricks/tet/objects.hpp"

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
 * A visit provisions a card that holds no header of this run, loads the card, clears ring entries whose reports the
 * root has committed in this host's history, reports pending entries this host has not reported, runs the class's
 * device adapter and logic for the visit's input, commits the card and only then journals the new event's report in
 * this host's history. See tet/docs/guests.md.
 */
class Host {
  public:
    /// JS arena of one hosted class: guest logic and its device adapter are small. 12 KiB on a 32-bit board.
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
            NotHosted,    ///< This host runs no class of the card, or no guest class at all; or nothing gave it one.
        };

        Outcome outcome = Outcome::NotHosted;
        CardStore::Status card = CardStore::Status::Ok;
        std::uint32_t class_id = 0;
        DeviceId card_id = 0;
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

        /// The card id, once the card was read.
        std::optional<DeviceId> id() const {
            if (outcome == Outcome::Rejected || outcome == Outcome::NotHosted)
                return std::nullopt;

            return card_id;
        }
    };

    /// Appends a report to this host's own history; returns its sequence once durable.
    using Submit = std::function<std::optional<std::uint32_t>(const SessionGame::Payload&)>;

    /**
     * Load every guest class that `host_class` (a class index) may host, with its device adapter for `device_type`.
     * @param run The run's tag on cards (`CardStore::run_tag`).
     * @param host This host's MAC, the device adapter's `host` argument.
     * @param cards The setup's card rows, kept by reference, which give a provisioned card its class and values.
     * @throws std::runtime_error If a class's code disagrees with its card layout, or too many classes are hosted.
     */
    Host(const PackageIndex& index, const PackageCode& code, std::size_t host_class, std::string_view device_type,
         std::uint32_t run, DeviceId host, std::span<const tet::Setup::Card> cards = {},
         std::size_t arena = arena_bytes)
        : m_run(run), m_host(host), m_cards(cards) {
        if (const auto provisions = index.classes[host_class].provisions)
            m_default = *provisions + 1u;

        for (std::size_t i = 0; i < index.classes.size(); ++i) {
            const auto& guest = index.classes[i].guest;

            if (!guest || !((guest->hosts >> host_class) & 1))
                continue;

            if (m_classes.size() == device_limits::hosted_classes)
                throw std::runtime_error("host hosts too many guest classes");

            auto game = load_class<SessionGame>(index, code, i, index.adapter_range(i, device_type), arena);

            if (game->state_bytes() > 4 * std::size_t{guest->state_pages} ||
                4 * std::size_t{guest->state_pages} > game->state_bytes() + 3 || game->target_count() != guest->targets)
                throw std::runtime_error("guest class code does not match its card layout");

            m_classes.push_back({.class_id = static_cast<std::uint32_t>(i + 1),
                                 .name = index.classes[i].name,
                                 .layout = *guest,
                                 .game = std::move(game)});
        }
    }

    bool empty() const {
        return m_classes.empty();
    }

    /**
     * One visit. `input` names the host's hardware event for the card's device adapter; empty, or `active` false, runs
     * no event but still clears confirmed entries and reports pending ones.
     */
    Visit visit(CardSession& card, const std::string& input, DeviceTime time, bool active, const SessionReplica& own,
                const Submit& submit) {
        remember_history(own);

        Visit result;
        CardImage::Header header;
        auto* hosted = m_classes.empty() ? nullptr : open(card, header, result);

        if (!hosted)
            return result;

        result.class_id = hosted->class_id;
        auto store = this->store(card, *hosted);
        CardImage image;
        result.card = store.load(header, image);

        if (result.card != CardStore::Status::Ok) {
            result.outcome = Visit::Outcome::Rejected;
            return result;
        }

        result.card_id = image.header.card;
        result.slot = image.slot;
        auto next = image.slot;
        clear_confirmed(image, store.ring(), own, next, result);
        report_pending(image, next, hosted->class_id, submit, result);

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
        auto position = free_position(store.ring(), image.slot.pending | next.pending);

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
            position = free_position(store.ring(), image.slot.pending | next.pending);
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
        std::string name;
        PackageIndex::Guest layout;
        std::unique_ptr<SessionGame> game;
    };

    CardStore store(CardSession& card, const Hosted& hosted) const {
        return {card, hosted.layout, hosted.class_id, m_run};
    }

    /// A report in this host's history: its sequence tells when the root has committed it.
    struct Remembered {
        PackedId card;
        std::uint16_t number; ///< At most `CardStore::max_events`.
        std::uint32_t sequence;
        Origin origin;
    };
    static_assert(sizeof(Remembered) == 16);

    std::uint32_t m_run;
    DeviceId m_host;
    std::span<const tet::Setup::Card> m_cards;
    std::uint32_t m_default = 0; ///< The class a card gets that no card row names; 0: none.
    std::vector<Hosted> m_classes;
    std::array<Remembered, remembered_reports> m_remembered{};
    std::size_t m_remembered_count = 0;
    bool m_history_read = false;
    Origin m_origin = 1; ///< This host's origin in its own history.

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

    Hosted* find(const std::string& name) {
        for (auto& hosted : m_classes) {
            if (hosted.name == name)
                return &hosted;
        }

        return nullptr;
    }

    /// The first card row that matches: one naming the card's UID, else the first matching its persistent page.
    const tet::Setup::Card* matching_row(DeviceId id, const std::optional<CardLabel>& label) const {
        using Card = tet::Setup::Card;

        for (const auto& row : m_cards) {
            if (row.match == Card::uid_match && row.uid == id)
                return &row;
        }

        for (const auto& row : m_cards) {
            const auto page = row.match && !(row.match & Card::uid_match);

            if (label && page && (!(row.match & Card::colour_match) || row.colour == label->colour) &&
                (!(row.match & Card::marking_match) || row.marking == label->marking))
                return &row;
        }

        return nullptr;
    }

    /**
     * The class of the card under its header of this run; a card that has none is provisioned first with the class
     * and values of its first matching row or this host's default. None, with `result` saying why, if the card cannot
     * be used here.
     */
    Hosted* open(CardSession& card, CardImage::Header& header, Visit& result) {
        const auto reject = [&](CardStore::Status status) -> Hosted* {
            result.outcome = Visit::Outcome::Rejected;
            result.card = status;
            return nullptr;
        };
        const auto id = CardStore::id(card);
        std::optional<CardImage::Header> found;
        std::optional<CardLabel> label;

        if (!id || !CardStore::model(card))
            return reject(CardStore::Status::Unsupported);

        result.card_id = *id;

        if (!CardStore::read_header(card, found))
            return reject(CardStore::Status::Unreadable);

        const auto current = found && found->run == m_run;

        if (!current && !CardStore::read_label(card, label))
            return reject(CardStore::Status::Unreadable);

        // First match decides: a row naming a class this host does not run leaves the card unhosted here.
        const auto* matched = current ? nullptr : matching_row(*id, label);
        auto* hosted = current ? find(found->class_id()) : matched ? find(matched->class_name) : find(m_default);

        if (!hosted)
            return nullptr;

        if (const auto status = store(card, *hosted).check(); status != CardStore::Status::Ok)
            return reject(status);

        if (current) {
            header = *found;
            return hosted;
        }

        std::vector<SetupEntry> values;

        for (const auto& value : matched ? std::span(matched->values) : std::span<const tet::Setup::Value>{})
            values.push_back({.key = value.key, .value = value.value});

        SetupContext setup{.mac = {}, .run_seed = m_run, .row = values};

        for (unsigned byte = 0; byte < 6; ++byte)
            setup.mac[byte] = static_cast<std::uint8_t>(*id >> (8 * (5 - byte)));

        const CardImage::Slot state{.state = hosted->game->initial(setup), .targets = hosted->game->initial_targets(setup)};
        const auto commit = store(card, *hosted).provision(state, header);

        if (commit != CardStore::Commit::Committed) {
            result.outcome = outcome(commit);
            return nullptr;
        }

        return hosted;
    }

    static std::optional<std::size_t> free_position(std::size_t ring, std::uint32_t taken) {
        for (std::size_t p = 0; p < ring; ++p) {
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

    void remember(DeviceId card, std::uint16_t number, std::uint32_t sequence, Origin origin) {
        if (m_remembered_count == m_remembered.size()) {
            // Forget the oldest; at worst a pending entry is reported again and the root drops the duplicate.
            std::move(m_remembered.begin() + 1, m_remembered.end(), m_remembered.begin());
            --m_remembered_count;
        }

        m_remembered[m_remembered_count++] = {.card = card, .number = number, .sequence = sequence, .origin = origin};
    }

    const Remembered* remembered(DeviceId card, std::uint32_t number) const {
        for (std::size_t i = 0; i < m_remembered_count; ++i) {
            if (m_remembered[i].card == card && m_remembered[i].number == number)
                return &m_remembered[i];
        }

        return nullptr;
    }

    /// Clear ring entries whose reports the root has committed in this host's history.
    void clear_confirmed(const CardImage& image, std::size_t ring, const SessionReplica& own, CardImage::Slot& next,
                         Visit& result) const {
        next.revision = image.slot.revision + 1;

        for (std::size_t p = 0; p < ring; ++p) {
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
        entry = {.number = number, .bytes = bytes};
        report = CardReport{.class_id = static_cast<std::uint8_t>(hosted.class_id),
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
        std::uint32_t reporter; ///< Owner number of the first host whose history carried it.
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
    std::vector<Event> card(DeviceId card) const {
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
    std::map<std::pair<DeviceId, std::uint32_t>, Event> m_events;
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

        // A report carries the card's ring entry as the card holds it, so every honest copy is identical.
        if (it->second.report == report)
            ++m_counts.duplicates;
        else
            ++m_counts.conflicts;
    }
};

} // namespace bricks::tet::bayou
