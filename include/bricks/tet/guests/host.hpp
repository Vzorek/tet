#pragma once

#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/guests/card.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/session_control.hpp"
#include "bricks/tet/setup_validation.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Runs guest classes on a host: one card per visit, executed against the card's own state.
 *
 * A visit provisions a card that holds no header of this session and loads the card. For the visit's input it then runs,
 * against the card's state (a partial-root runtime class): the session's timeline events the card missed, each at its own
 * game time; the host's `onEnter` for the guest's class (on the host's own play, `Own`), the guest's `onEnter` for the
 * host's class, and the class's device adapter and logic; a transaction between the two the host's play resolves
 * whole at once. It commits the card and only then hands the visit to the host's own play, which journals it as one
 * of its own: no later host reports it. See docs/cards.md.
 */
class Host {
  public:
    /// What a visit did.
    struct Visit {
        enum class Outcome {
            Committed,    ///< What applied is on the card, and in the host's journal unless `journaled` says otherwise.
            NoEvent,      ///< Paused, or nothing applied: nothing written.
            NotCommitted, ///< The card left before the commit page: its previous state stands, nothing is reported.
            Ambiguous,    ///< The commit page may or may not have landed: not reported; the next host sees which.
            Rejected,     ///< The card cannot be used: see `card`.
            NotHosted,    ///< This host runs no class of the card, or no guest class at all; or nothing gave it one.
        };

        Outcome outcome = Outcome::NotHosted;
        CardStore::Status card = CardStore::Status::Ok;
        std::uint32_t class_id = 0;
        DeviceId card_id = 0;
        std::uint32_t number = 0; ///< Card event number of the last committed run.
        bool event_applied = false; ///< The event itself applied, not only what else a visit runs (`onEnter`).
        bool event_refused = false; ///< The event's guard or bound failed, or what it sent did not fit the host.
        bool journaled = false; ///< The host's play journaled the committed visit.
        CardImage::Slot slot{}; ///< The state the card holds after the visit.
        const SessionGame* game = nullptr; ///< The card's class, once the card was read.

        /// Why the card was refused, for its renderer (`Guest::refused`): the card's status, "NotHosted",
        /// "NoEvent" if nothing applied, or empty.
        std::string_view refused() const {
            if (outcome == Outcome::Rejected)
                return name(card);

            return outcome == Outcome::NotHosted ? "NotHosted" : outcome == Outcome::NoEvent ? "NoEvent" : "";
        }

        /// The card id, once the card was read.
        std::optional<DeviceId> id() const {
            if (outcome == Outcome::Rejected || outcome == Outcome::NotHosted)
                return std::nullopt;

            return card_id;
        }
    };

    /// A guest that entered, until it leaves: all its host's `onLeave` sees of it.
    struct Leaving {
        DeviceId card = 0;
        std::uint32_t class_index = 0;
    };

    class Own;

    /**
     * What a visit's guest reads: its host's reads, with its host, of class `host_class`, the neighbor `host`, whose
     * values are its play's (`Own::value`).
     */
    class Visiting final : public Reads {
      public:
        Visiting(const Reads& host_reads, const Own& host_play, DeviceId host, std::uint32_t host_class)
            : m_host(host_reads), m_play(host_play), m_visited(host), m_visited_class(host_class) {}

        /// Field `code` of `state`, a state of `game`, or `absent` if `game` has no such field.
        static std::uint64_t value(const SessionGame& game, const SessionGame::State& state, std::uint32_t code,
                                   std::uint32_t absent) {
            for (std::size_t i = 0; i < game.field_count(); ++i) {
                if (game.field(i).code == code)
                    return game.value(state, i);
            }

            for (std::size_t i = 0; i < game.component_count(); ++i) {
                if (game.component(i).code == code)
                    return game.value(state, game.field_count() + i);
            }

            return absent;
        }

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            return m_host.lvar(code, slot);
        }

        std::uint32_t neighborhood(Observation aggregate, std::uint32_t code,
                                   const NeighborQuery& among) const override {
            return m_host.neighborhood(aggregate, code, among);
        }

        DeviceId neighbor(const NeighborQuery& query) const override {
            return query.class_index == m_visited_class ? m_visited : m_host.neighbor(query);
        }

        std::uint64_t neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const override;

        std::optional<std::uint32_t> heard(DeviceId owner) const override {
            return m_host.heard(owner);
        }

        std::optional<std::uint32_t> heard(Observation aggregate, std::uint32_t code,
                                           const NeighborQuery& among) const override {
            return m_host.heard(aggregate, code, among);
        }

        std::optional<std::int32_t> shared(std::uint32_t slot) const override {
            return m_host.shared(slot);
        }

        std::uint32_t physical(std::uint32_t index) const override {
            return m_host.physical(index);
        }

      private:
        const Reads& m_host;
        const Own& m_play;
        DeviceId m_visited;
        std::uint32_t m_visited_class;
    };

    /// The guest on the reader, a neighbor of its host, with its state as last read from the card or written to it; in a
    /// visit, as the visit has it.
    struct Neighbor {
        DeviceId card;
        std::uint32_t class_index;
        const SessionGame& game;
        CardImage::Slot slot;

        /// Its field `code`, or `absent` if its class has no such field.
        std::uint64_t value(std::uint32_t code, std::uint32_t absent) const {
            return Visiting::value(game, slot.state, code, absent);
        }
    };

    /// The guest of a visit, which a transaction with its host changes: its class, id and reads, its card slot, and the
    /// run its rules' contexts name.
    struct Guest {
        SessionGame& game;
        DeviceId card;
        std::uint32_t class_index;
        const Reads& reads;
        CardImage::Slot& slot;
        std::uint32_t session;

        /// The context of the guest's next card event, with `counterpart`.
        ExecutionContext context(DeviceId counterpart = 0) const {
            return {.id = {.origin = 1, .sequence = slot.events + 1},
                    .timestamp = slot.events + 1,
                    .epoch = session,
                    .origin_identity = card,
                    .owner_identity = card,
                    .counterpart = counterpart};
        }
    };

    /// What one run sends, held until it applied and the host's play took it (`Own::take`).
    class Held final : public Effects {
      public:
        struct Start {
            std::uint32_t type;
            DeviceId owner;
            std::vector<std::uint8_t> data;
            std::uint32_t game_time;
        };

        std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> requests;
        std::vector<Start> starts;
        std::vector<shared::Part> parts;
        std::vector<std::uint8_t> answer; ///< A responder's answer entry's answer (`replied`).
        bool replied = false;
        std::vector<Write> writes; ///< What it wrote of values that are not amounts, in order (`Effects::wrote`).

        void request(std::uint32_t type, std::span<const std::uint8_t> data) override {
            requests.push_back({type, {data.begin(), data.end()}});
        }

        void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}

        void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}

        void start(std::uint32_t type, DeviceId owner, std::span<const std::uint8_t> data,
                   std::uint32_t game_time) override {
            starts.push_back({type, owner, {data.begin(), data.end()}, game_time});
        }

        void share(const shared::Part& part) override {
            parts.push_back(part);
        }

        void wrote(const Write& write) override {
            writes.push_back(write);
        }

        void reply(std::uint32_t, std::span<const std::uint8_t> values) override {
            answer.assign(values.begin(), values.end());
            replied = true;
        }

        /// Passes the requests and shared changes on; a start is its host's to resolve.
        void pass(Effects& to) const {
            for (const auto& [type, data] : requests)
                to.request(type, data);

            for (const auto& part : parts)
                to.share(part);
        }
    };

    /// The host's own play, which takes a visit's event as one of its own (`partial::LocalPlay`).
    class Own {
      public:
        /// What a visit's guest runs with: the host's reads, and where its recorded values go.
        struct Turn {
            const Reads& reads;
            SessionGame::RecordBytes values;
        };

        virtual ~Own() = default;

        /// A visit starts at `time`: nothing staged, and the host's reads then.
        virtual Turn begin(DeviceTime time) = 0;

        /// The host's field `code` as the visit's records so far leave it, which its guest reads; else `absent`.
        virtual std::uint64_t value(std::uint32_t code, std::uint32_t absent) const = 0;

        /// Stages what one applied run of `guest`, its state in its slot, sent as the host's own, and resolves the
        /// transaction it started with the host, if any, ending the guest's part in its slot; false, refusing the
        /// run, if that does not fit the host's outbox or journal.
        virtual bool take(const Held& sent, Guest& guest) = 0;

        /// The host's `onEnter` for `guest`, if it has one, on a candidate of its state, and the transaction it starts
        /// with the guest, if any: kept for `journal`, dropped by the next `begin`. True if it applied.
        virtual bool enter(Guest& guest, DeviceTime time) = 0;

        /// Journals a visit the card committed, at device clock `now`: the host's records and what both sent, then
        /// the visit; true once durable.
        virtual bool journal(const Visit& visit, std::uint64_t now) = 0;

        /// `guest`, of the last committed visit, left: the host's `onLeave`, which sees only its id.
        virtual void leave(const Leaving& guest, DeviceTime time) = 0;
    };

    /**
     * Load every guest class that `host_class` (a class index) may host, with its device adapter for `device_type`,
     * into `engine`, the JS engine of the host's own class, when the session loads: a visit then needs no flash read and
     * no load, which could fail at tap time. They load before the host's own class, the order that needs least arena
     * (docs/architecture.md).
     * @param run The session's tag on cards (`CardStore::session_tag`).
     * @param host This host's MAC, the device adapter's `host` argument.
     * @param setup The setup, kept by reference: its card rows give a provisioned card its class and values, beside
     * its game-wide values. None: every card gets this host's default.
     * @throws std::runtime_error If a class's code disagrees with its card layout.
     */
    Host(const PackageIndex& index, const PackageCode& code, std::size_t host_class, std::string_view device_type,
         std::uint32_t session, DeviceId host, const std::shared_ptr<JsEngine>& engine,
         const tet::Setup* setup = nullptr)
        : m_index(index), m_session(session), m_host(host),
          m_class(static_cast<std::uint32_t>(host_class)), m_setup(setup) {
        if (const auto provisions = index.classes[host_class].provisions)
            m_default = *provisions + 1u;

        for (std::size_t i = 0; i < index.classes.size(); ++i) {
            const auto& guest = index.classes[i].guest;

            if (!guest || !((guest->hosts >> host_class) & 1))
                continue;

            m_classes.push_back({.class_id = static_cast<std::uint32_t>(i + 1),
                                 .name = index.classes[i].name,
                                 .layout = *guest,
                                 .game = load(index, code, i, *guest, index.adapter_range(i, device_type), engine)});

            // A card's param of setup names shows its name on the host (docs/screens.md).
            if (m_setup)
                m_classes.back().game->setup_names(m_setup->names);
        }
    }

    bool empty() const {
        return m_classes.empty();
    }

    /// The guest on the reader, or null if there is none, or it was refused.
    const Neighbor* neighbor() const {
        return m_neighbor ? &*m_neighbor : nullptr;
    }

    /**
     * One visit in the session of `timeline`. `input` names the host's hardware event for the card's device adapter.
     * `active` false runs nothing and writes nothing but a provisioning, and before the session's first start not that.
     * Whatever applied is committed: the missed timeline events and both `onEnter`s also without an event, or before a refused one.
     */
    /// In provisioning: sets the organizer's values on a card's state; true if it changed it (docs/cards.md).
    using Prepare = std::function<bool(DeviceId card, const SessionGame& game, SessionGame::State& state)>;

    /**
     * One visit in provisioning: like a paused one, but a card new to the session is provisioned also before the first
     * start, and what `prepare` sets is written to the card. Neither the host's journal nor its rules see it.
     */
    Visit visit(CardSession& card, const std::string& input, DeviceTime time, Own& own, const Timeline& timeline,
                const Prepare& prepare) {
        return visit(card, input, time, false, own, timeline, &prepare);
    }

    Visit visit(CardSession& card, const std::string& input, DeviceTime time, bool active, Own& own,
                const Timeline& timeline, const Prepare* prepare = nullptr) {
        // A guest still entered, whose host has not seen it leave, leaves first.
        left(own, time, active);

        const auto turn = own.begin(time);
        Visit result;
        CardImage::Header header;
        auto* hosted = m_classes.empty() ? nullptr : open(card, header, result, timeline.game_events(),
                                                         active || prepare || timeline.boundaries() != 0);

        if (!hosted)
            return result;

        result.class_id = hosted->class_id;
        result.game = hosted->game.get();
        auto store = this->store(card, *hosted);
        CardImage image;
        result.card = store.load(header, image);

        if (result.card != CardStore::Status::Ok) {
            result.outcome = Visit::Outcome::Rejected;
            return result;
        }

        result.card_id = image.header.card;
        result.slot = image.slot;
        result.outcome = Visit::Outcome::NoEvent;
        const auto class_index = hosted->class_id - 1;
        m_neighbor.emplace(Neighbor{
            .card = image.header.card, .class_index = class_index, .game = *hosted->game, .slot = image.slot});

        if (!active) {
            if (prepare && (*prepare)(image.header.card, *hosted->game, m_neighbor->slot.state))
                write(store, image, result);

            return result;
        }

        auto& next = m_neighbor->slot;
        const Visiting reads(turn.reads, own, m_host, m_class);
        Guest guest{.game = game(*hosted),
                    .card = image.header.card,
                    .class_index = class_index,
                    .reads = reads,
                    .slot = next,
                    .session = m_session};

        if (!run(guest, image, input, time, timeline, turn, own, result))
            return result;

        next.revision = image.slot.revision + 1;
        const auto committed = store.commit(image, next);
        result.outcome = outcome(committed);

        if (committed != CardStore::Commit::Committed) {
            m_neighbor.reset();
            return result;
        }

        result.slot = next;
        result.number = next.events;
        result.journaled = own.journal(result, time.now);
        m_guest = Leaving{.card = result.card_id, .class_index = class_index};
        return result;
    }

    /// The guest left the reader, and is no neighbor; `own`'s `onLeave` for that of the last committed visit, once per
    /// visit, when `active`.
    void left(Own& own, DeviceTime time, bool active) {
        m_neighbor.reset();

        if (!active)
            return;

        if (const auto guest = std::exchange(m_guest, std::nullopt))
            own.leave(*guest, time);
    }

  private:
    struct Hosted {
        std::uint32_t class_id;
        std::string name;
        PackageIndex::Guest layout;
        std::unique_ptr<SessionGame> game;
    };

    CardStore store(CardSession& card, const Hosted& hosted) const {
        return {card, hosted.layout, hosted.class_id, m_session};
    }

    PackageIndex m_index;
    std::uint32_t m_session;
    DeviceId m_host;
    std::uint32_t m_class; ///< The host's class index.
    const tet::Setup* m_setup;
    std::uint32_t m_default = 0; ///< The class a card gets that no row matches; 0: none.
    std::vector<Hosted> m_classes;
    std::optional<Leaving> m_guest; ///< The guest of the last committed visit, until it leaves.
    std::optional<Neighbor> m_neighbor; ///< The guest on the reader.

    /// Guest class `class_index` in `engine`, with `layout` on its cards.
    static std::unique_ptr<SessionGame> load(const PackageIndex& index, const PackageCode& code, std::size_t class_index,
                                             const PackageIndex::Guest& layout,
                                             const std::optional<PackageIndex::Range>& adapter,
                                             const std::shared_ptr<JsEngine>& engine) {
        auto game = load_class<SessionGame>(index, code, class_index, adapter, engine);

        if (game->state_bytes() > 4 * std::size_t{layout.state_pages} ||
            4 * std::size_t{layout.state_pages} > game->state_bytes() + 3)
            throw std::runtime_error("guest class code does not match its card layout");

        return game;
    }

    static SessionGame& game(const Hosted& hosted) {
        return *hosted.game;
    }

    /// Writes the neighbor's slot to the card, outside the game: the organizer's values in provisioning.
    template <class Store> void write(Store& store, const CardImage& image, Visit& result) {
        auto& next = m_neighbor->slot;
        next.revision = image.slot.revision + 1;
        const auto committed = store.commit(image, next);
        result.outcome = outcome(committed);

        if (committed != CardStore::Commit::Committed) {
            m_neighbor.reset();
            return;
        }

        result.slot = next;
        result.number = next.events;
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

    Hosted* find(const std::string& name) {
        for (auto& hosted : m_classes) {
            if (hosted.name == name)
                return &hosted;
        }

        return nullptr;
    }

    /// The first card row that matches: one naming the card's UID, else the first matching its persistent page.
    const tet::Setup::Row* matching_row(DeviceId id, const std::optional<CardLabel>& label) const {
        using Row = tet::Setup::Row;

        if (!m_setup)
            return nullptr;

        for (const auto& row : m_setup->rows) {
            if (row.match == Row::uid_match && row.id == id)
                return &row;
        }

        for (const auto& row : m_setup->rows) {
            const auto page = row.match && !(row.match & ~(Row::colour_match | Row::marking_match));

            if (label && page && (!(row.match & Row::colour_match) || row.colour == label->colour) &&
                (!(row.match & Row::marking_match) || row.marking == label->marking))
                return &row;
        }

        return nullptr;
    }

    /**
     * The class of the card under its header of this session; a card that has none is provisioned first, if it
     * `provisions`, with the class and values of its first matching row or this host's default. None, with `result`
     * saying why, if the card cannot be used here.
     */
    Hosted* open(CardSession& card, CardImage::Header& header, Visit& result, std::uint32_t timeline,
                 bool provisions) {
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

        const auto current = found && found->session == m_session;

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

        if (!provisions) {
            result.outcome = Visit::Outcome::NoEvent;
            return nullptr;
        }

        const auto values = m_setup ? tet::setup_entries(m_index.keys, *m_setup, matched) : std::vector<SetupEntry>{};

        const SetupContext setup{.mac = id_bytes(*id), .session_seed = m_session, .row = values};

        // A card provisioned mid-session has missed no timeline event: it starts with the session's state of play.
        const CardImage::Slot state{.timeline = timeline, .state = game(*hosted).initial(setup)};
        const auto commit = store(card, *hosted).provision(state, header);

        if (commit != CardStore::Commit::Committed) {
            result.outcome = outcome(commit);
            return nullptr;
        }

        return hosted;
    }

    /// Runs `call` on the guest's state as its next card event; applied and taken by the host's play, it takes that
    /// number. False if refused, the guest unchanged.
    static bool apply(Guest& guest, const SessionGame::Call& call, Own& own) {
        if (guest.slot.events + 1 == 0)
            return false;

        const auto before = guest.slot;
        auto after = guest.slot.state;
        Held held;

        if (guest.game.execute(after, call, guest.context(), guest.reads, held) != SessionGame::Outcome::Applied)
            return false;

        guest.slot.state = after;
        ++guest.slot.events;

        if (!own.take(held, guest))
            guest.slot = before;

        return guest.slot.events != before.events;
    }

    /**
     * Runs the visit against the guest's state: the timeline events it missed, in order at their game times;
     * the host's `onEnter` for the guest's class; the guest's `onEnter` for the host's (`arrive`); then the device
     * adapter and the event, of which `result` says whether it applied or was refused. True if anything applied.
     */
    bool run(Guest& guest, const CardImage& image, const std::string& input, DeviceTime time, const Timeline& timeline,
             const Own::Turn& turn, Own& own, Visit& result) {
        auto& game = guest.game;
        auto& next = guest.slot;
        std::uint32_t position = 0;

        for (const auto& entry : timeline._entries) {
            if (!entry.game() || ++position <= next.timeline)
                continue;

            const auto game_time =
                static_cast<std::uint32_t>(std::min<std::uint64_t>(timeline.elapsed(entry.time), UINT32_MAX));
            std::optional<SessionGame::Call> reaction;

            try {
                reaction = game.reaction(entry.type, entry.args, game_time, turn.values, &guest.reads);
            } catch (const std::runtime_error&) {
                // Not made, as a resident's failed poll: the event is applied without it.
            }

            // A reaction refused leaves the event applied, as on a resident.
            if (reaction)
                apply(guest, *reaction, own);

            next.timeline = position;
        }

        const auto entered = own.enter(guest, time);
        arrive(guest, time, turn, own);
        std::optional<SessionGame::Call> call;

        try {
            call = game.input(input, next.state, time, guest.reads, turn.values, m_host);

            // Of a branched event's arms, the first whose guard holds.
            if (call)
                call = game.first_arm(*call, next.state, time.game, guest.reads, turn.values,
                                      [&](const SessionGame::Call& arm) { return holds(guest, arm); });
        } catch (const HardError&) {
            throw; // An arm's logic failed, not its poll.
        } catch (const std::runtime_error&) {
            result.event_refused = true;
        }

        if (call)
            (apply(guest, *call, own) ? result.event_applied : result.event_refused) = true;

        return entered || next.events != image.slot.events || next.timeline != image.slot.timeline;
    }

    /**
     * The guest's `enter` for this host's class: its events,
     * one per arm of its `guards` and `match`, in their order; the first whose guard holds runs, applied or refused, and
     * no other. The card decides what its visit does, and starts a transaction to change its host.
     */
    void arrive(Guest& guest, DeviceTime time, const Own::Turn& turn, Own& own) const {
        for (const auto& trigger : guest.game.triggers()) {
            if (trigger.kind != SessionGame::Encounter::Enter || trigger.query.class_index != m_class)
                continue;

            std::optional<SessionGame::Call> call;

            try {
                call = guest.game.encounter(trigger.code, m_host, guest.slot.state, time.game, guest.reads, turn.values);
            } catch (const std::runtime_error&) {
                continue; // A failed poll: its guard does not hold.
            }

            if (!call || !holds(guest, *call))
                continue;

            apply(guest, *call, own);
            return;
        }
    }

    /// Whether `call`'s guard holds on the guest's state; nothing changes.
    static bool holds(Guest& guest, const SessionGame::Call& call) {
        auto probe = guest.slot.state;
        Held held;
        return guest.game.execute(probe, call, guest.context(), guest.reads, held, SessionGame::Phases::Guard) ==
               SessionGame::Outcome::Applied;
    }
};

inline std::uint64_t Host::Visiting::neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const {
    return owner == m_visited ? m_play.value(code, absent) : m_host.neighbor_value(owner, code, absent);
}

} // namespace bricks::tet::bayou
