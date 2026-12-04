#pragma once

#include "bricks/tet/bayou/history_router.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief One publication frame: values of one owner's fields of one scope, read at one revision of its history.
 *
 * Neighborhood and global frames carry field values; environment frames carry the owner's history's cumulative
 * contributions to environment fields (its component, revision 0). Codes are owner class × 65536 + field code, in
 * ascending order, so a frame holds each field at most once. See tet/docs/publications.md.
 */
struct PublicationFrame {
    enum class Kind : std::uint8_t { Neighborhood = 1, Global = 2, Environment = 3 };

    struct Entry {
        std::uint32_t code = 0;
        std::uint32_t value = 0;
        bool operator==(const Entry&) const = default;
    };

    static constexpr std::uint8_t tag = 0xbc;
    /// Tag, kind, epoch, owner, revision and count; then code and value per entry, as varints of at most five bytes.
    static constexpr std::size_t header_bytes = 1 + 1 + 5 + 5 + 5 + 1;
    static constexpr std::size_t entry_bytes = 5 + 5;
    static constexpr std::size_t max_entries = 16;
    static_assert(header_bytes + max_entries * entry_bytes <= link_datagram_bytes,
                  "a publication frame must fit one datagram");

    Kind kind = Kind::Neighborhood;
    std::uint32_t epoch = 0;
    std::uint32_t owner = 0;
    std::uint32_t revision = 0;
    std::uint8_t count = 0;
    std::array<Entry, max_entries> entries{};

    std::span<const Entry> values() const {
        return {entries.data(), count};
    }

    std::optional<std::size_t> encode(std::span<std::uint8_t> output) const {
        detail::PacketWriter writer(output.first(std::min(output.size(), link_datagram_bytes)));

        if (!valid())
            return std::nullopt;

        bool fits = writer.byte(tag) && writer.byte(static_cast<std::uint8_t>(kind)) && writer.number(epoch) &&
                    writer.number(owner) && writer.number(revision) && writer.byte(count);

        for (const auto& entry : values())
            fits = fits && writer.number(entry.code) && writer.number(entry.value);

        if (!fits)
            return std::nullopt;

        return writer.size();
    }

    /// Empty for anything malformed: another tag, an unknown kind, too many entries, codes out of order, extra bytes.
    static std::optional<PublicationFrame> decode(std::span<const std::uint8_t> bytes) {
        PublicationFrame frame;
        detail::PacketReader reader(bytes);
        std::uint8_t first = 0;
        std::uint8_t kind = 0;

        if (!reader.byte(first) || first != tag || !reader.byte(kind) || !reader.number(frame.epoch) ||
            !reader.number(frame.owner) || !reader.number(frame.revision) || !reader.byte(frame.count) ||
            frame.count > max_entries)
            return std::nullopt;

        frame.kind = static_cast<Kind>(kind);

        for (auto& entry : std::span(frame.entries).first(frame.count)) {
            if (!reader.number(entry.code) || !reader.number(entry.value))
                return std::nullopt;
        }

        if (!reader.done() || !frame.valid())
            return std::nullopt;

        return frame;
    }

  private:
    bool valid() const {
        if (kind < Kind::Neighborhood || kind > Kind::Environment || owner == 0 || count == 0 || count > max_entries)
            return false;

        if (kind == Kind::Environment && revision != 0)
            return false;

        for (std::size_t i = 0; i < count; ++i) {
            if (entries[i].code == 0 || (i && entries[i - 1].code >= entries[i].code))
                return false;
        }

        return true;
    }
};

/// One owner's field in a publication table.
struct PublicationEntry {
    std::uint32_t owner = 0; ///< Zero for a free slot.
    std::uint32_t code = 0;
    std::uint32_t value = 0;
    std::uint32_t revision = 0;
    std::uint32_t heard = 0; ///< Local time it was last learnt, confirmed by a neighbour or sent, modulo 2^32.
    bool pending = false;    ///< Learnt or found newer than a neighbour's: pass it on.
};

/// What joining a value into a publication table did.
enum class PublicationMerge : std::uint8_t {
    Learned, ///< The entry is new or newer than what was stored.
    Same,    ///< Equal to what was stored.
    Behind,  ///< Older than what was stored: whoever sent it lacks this resident's value.
    Refused, ///< No free slot.
};

/**
 * @brief Fixed table of published values, one entry per owner and field code.
 *
 * Values join by the larger (revision, value) pair, so frames may be lost, repeated or reordered. Environment
 * components use revision 0 and join by maximum. Entries remember when they were last confirmed and whether they
 * should be passed on. Nothing is allocated. See tet/docs/publications.md for the sizes.
 */
template <std::size_t Slots> class PublicationTable {
  public:
    using Entry = PublicationEntry;
    using Merge = PublicationMerge;

    /**
     * @param evict_after_ms When set, an entry not heard for this long is free, and when the table is full the entry
     * heard longest ago makes room. Otherwise entries stay and a new key is refused when the table is full.
     */
    explicit PublicationTable(std::optional<std::uint32_t> evict_after_ms = std::nullopt)
        : m_evict_after_ms(evict_after_ms) {}

    void clear() {
        m_entries = {};
    }

    Merge merge(std::uint32_t owner, std::uint32_t code, std::uint32_t value, std::uint32_t revision,
                std::uint64_t local_ms) {
        const auto now = static_cast<std::uint32_t>(local_ms);
        auto* entry = find(owner, code, local_ms);

        if (!entry) {
            entry = free_slot(local_ms);

            if (!entry)
                return Merge::Refused;

            *entry = {.owner = owner, .code = code, .value = value, .revision = revision, .heard = now};
            return Merge::Learned;
        }

        if (std::pair(revision, value) < std::pair(entry->revision, entry->value))
            return Merge::Behind;

        const auto learned = std::pair(revision, value) != std::pair(entry->revision, entry->value);
        entry->revision = revision;
        entry->value = value;
        entry->heard = now;
        return learned ? Merge::Learned : Merge::Same;
    }

    /// The live entry of an owner's field, or nothing.
    const Entry* find(std::uint32_t owner, std::uint32_t code, std::uint64_t local_ms) const {
        for (const auto& entry : m_entries) {
            if (entry.owner == owner && entry.code == code && owner && live(entry, local_ms))
                return &entry;
        }

        return nullptr;
    }

    Entry* find(std::uint32_t owner, std::uint32_t code, std::uint64_t local_ms) {
        return const_cast<Entry*>(std::as_const(*this).find(owner, code, local_ms));
    }

    bool live(const Entry& entry, std::uint64_t local_ms) const {
        return entry.owner &&
               (!m_evict_after_ms || static_cast<std::uint32_t>(local_ms) - entry.heard <= *m_evict_after_ms);
    }

    std::span<Entry, Slots> entries() {
        return m_entries;
    }

    std::span<const Entry, Slots> entries() const {
        return m_entries;
    }

    std::size_t size(std::uint64_t local_ms) const {
        return static_cast<std::size_t>(std::count_if(m_entries.begin(), m_entries.end(),
                                                      [&](const auto& entry) { return live(entry, local_ms); }));
    }

  private:
    std::optional<std::uint32_t> m_evict_after_ms;
    std::array<Entry, Slots> m_entries{};

    Entry* free_slot(std::uint64_t local_ms) {
        Entry* oldest = nullptr;

        for (auto& entry : m_entries) {
            if (!live(entry, local_ms))
                return &entry;

            if (!oldest || entry.heard < oldest->heard)
                oldest = &entry;
        }

        return m_evict_after_ms ? oldest : nullptr;
    }
};

/**
 * @brief Publications of a run: a traffic class of `HistoryRouter` that spreads scoped field values between residents.
 *
 * - **Neighborhood:** a resident advertises its own neighborhood fields to its neighbours every `advertise_ms` and at
 *   once when they change. A receiver keeps the latest value of each owner it hears and forgets it after `expiry_ms`
 *   without hearing it again. Nobody passes them on.
 * - **Global:** a resident publishes its own global fields when they change and every `refresh_ms`, with its history's
 *   publication revision. Every resident keeps what it learns and passes on what was new to it, so values cross several
 *   hops and walking residents. The larger revision wins (monotonic fields grow with it).
 * - **Environment:** each history's cumulative contribution to each environment field (its component) spreads like a
 *   global value and joins by maximum. A field's value is the session's start value joined with every component.
 *
 * Frames go to neighbours only. Time is the resident's local clock. See tet/docs/publications.md.
 */
class PublicationTraffic final : public HistoryRouter::Traffic {
  public:
    using Kind = PublicationFrame::Kind;

    /// One field a history publishes.
    struct Field {
        std::uint32_t code = 0;
        Kind kind = Kind::Global;
        bool target = false;                ///< A monotonic field in the ledger, else a scalar in the state.
        std::uint8_t index = 0;             ///< Its state or target index.
        Lattice lattice = Lattice::Counter; ///< For a target: how it joins.
    };

    /// A device of the setup. `class_id` 0 when the resident does not have the game to tell.
    struct Member {
        std::uint32_t owner = 0;
        std::uint64_t mac = 0;
        std::uint32_t class_id = 0;
    };

    /**
     * A history this resident publishes from. A resident publishes its own; the full root publishes every owner's
     * environment components as well, as it holds all their histories.
     */
    struct Source {
        std::uint32_t owner = 0;
        const OwnerSession* history = nullptr;
        std::vector<Field> fields{};
        bool own = false; ///< This resident plays it: neighborhood and global fields are published too.
    };

    struct Run {
        std::uint32_t epoch = 0;
        std::vector<Member> roster{};
        std::vector<SetupEntry> environment{}; ///< Start values the root resolved, by field code.
    };

    /// A published value and the publisher's revision it was read at (0 for environment values).
    struct Value {
        std::uint32_t value = 0;
        std::uint32_t revision = 0;
        bool operator==(const Value&) const = default;
    };

    static constexpr std::size_t neighborhood_slots = 64;
    static constexpr std::size_t global_slots = 128;
    static constexpr std::size_t environment_slots = 64;
    static constexpr std::uint32_t advertise_ms = 5000;
    static constexpr std::uint32_t expiry_ms = 20'000;
    static constexpr std::uint32_t refresh_ms = 15'000;

    PublicationTraffic() = default;
    PublicationTraffic(const PublicationTraffic&) = delete;
    PublicationTraffic& operator=(const PublicationTraffic&) = delete;

    void open(Run run) {
        close();
        m_run = std::move(run);
        m_open = true;
    }

    void close() {
        m_open = false;
        m_run = {};
        m_sources.clear();
        m_lattices.clear();
        m_neighborhood.clear();
        m_global.clear();
        m_environment.clear();
        m_refresh_cursor = 0;
        m_next_refresh.reset();
    }

    /// Adds a history to publish from; it must outlive the run.
    void add(Source source) {
        std::sort(source.fields.begin(), source.fields.end(),
                  [](const auto& a, const auto& b) { return a.code < b.code; });

        for (const auto& field : source.fields) {
            if (field.kind == Kind::Environment && !lattice(field.code))
                m_lattices.push_back({.code = field.code, .lattice = field.lattice});
        }

        m_sources.push_back({.source = std::move(source)});
    }

    /// The neighborhood value of `owner`'s field while it is in reach: this resident's own, or one heard lately.
    std::optional<Value> neighborhood(std::uint32_t owner, std::uint32_t code, std::uint64_t local_ms) const {
        if (const auto own = live(owner, code, Kind::Neighborhood))
            return own;

        return stored(m_neighborhood, owner, code, local_ms);
    }

    /// The latest global value of `owner`'s field this resident knows.
    std::optional<Value> global(std::uint32_t owner, std::uint32_t code) const {
        if (const auto own = live(owner, code, Kind::Global))
            return own;

        return stored(m_global, owner, code, 0);
    }

    /**
     * The environment field's value as far as this resident knows: its start value joined with every component heard.
     * Empty when the field is unknown, or when this resident runs no class and so does not know whether it is a Flag.
     */
    std::optional<std::uint32_t> environment(std::uint32_t code) const {
        const auto baseline = std::find_if(m_run.environment.begin(), m_run.environment.end(),
                                           [&](const auto& entry) { return entry.key == code; });
        const auto kind = lattice(code);

        if (baseline == m_run.environment.end() || !kind)
            return std::nullopt;

        std::uint64_t sum = baseline->value;

        for (const auto& entry : m_environment.entries()) {
            if (entry.owner && entry.code == code)
                sum += entry.value;
        }

        if (*kind == Lattice::Flag)
            return sum ? 1 : 0;

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

    /// The environment component of one owner's history this resident knows, or nothing.
    std::optional<std::uint32_t> component(std::uint32_t owner, std::uint32_t code) const {
        if (const auto* entry = m_environment.find(owner, code, 0))
            return entry->value;

        return std::nullopt;
    }

    /// Neighbourhood entries heard and still in reach.
    std::size_t neighbours(std::uint64_t local_ms) const {
        return m_neighborhood.size(local_ms);
    }

    bool receive(std::uint64_t sender, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) override {
        if (bytes.empty() || bytes[0] != PublicationFrame::tag)
            return false;

        const auto frame = PublicationFrame::decode(bytes);

        if (!m_open || !frame || frame->epoch != m_run.epoch)
            return true;

        const auto* member = find_member(frame->owner);

        if (!member || !acceptable(*frame, *member, sender)) {
            ++_rejected;
            return true;
        }

        ++_received;

        switch (frame->kind) {
        case Kind::Neighborhood:
            for (const auto& entry : frame->values())
                count(m_neighborhood.merge(frame->owner, entry.code, entry.value, frame->revision, local_ms));

            break;
        case Kind::Global:
            if (auto* own = own_source(frame->owner)) {
                // A neighbour holds an older view of this resident's own values: publish them again.
                if (frame->revision < own->source.history->replica().publication_revision())
                    own->outbox[1].dirty = true;

                break;
            }

            join(m_global, *frame, local_ms);
            break;
        case Kind::Environment:
            join(m_environment, *frame, local_ms);
            break;
        }

        return true;
    }

    /// Own changed values first, then values learnt from others, then refreshes.
    std::optional<std::size_t> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (!m_open)
            return std::nullopt;

        read_sources(local_ms);

        if (const auto sent = publish(local_ms, output, true))
            return sent;

        if (const auto sent = forward(local_ms, output))
            return sent;

        if (const auto sent = publish(local_ms, output, false))
            return sent;

        return refresh(local_ms, output);
    }

    bool nearby() const override {
        return true;
    }

    std::size_t _sent = 0;      ///< Frames of this resident's own neighborhood and global values.
    std::size_t _forwarded = 0; ///< Frames of stored global values and environment components.
    std::size_t _received = 0;  ///< Frames accepted.
    std::size_t _rejected = 0;  ///< Frames of unknown owners, wrong classes or codes, or a neighborhood not its own.
    std::size_t _refused = 0;   ///< Values dropped because a table was full.

  private:
    /// When a group of this resident's own fields was last sent and what it held.
    struct Outbox {
        std::uint32_t digest = 0;
        std::uint32_t revision = 0;
        std::optional<std::uint64_t> sent{};
        std::size_t cursor = 0; ///< First field of the next frame when the group needs several.
        bool dirty = true;
    };

    struct Publisher {
        Source source;
        std::array<Outbox, 2> outbox{}; ///< Neighborhood, global.
    };

    struct EnvironmentLattice {
        std::uint32_t code;
        Lattice lattice;
    };

    using NeighborhoodTable = PublicationTable<neighborhood_slots>;
    using GlobalTable = PublicationTable<global_slots>;
    using EnvironmentTable = PublicationTable<environment_slots>;

    Run m_run{};
    bool m_open = false;
    std::vector<Publisher> m_sources;
    std::vector<EnvironmentLattice> m_lattices;
    NeighborhoodTable m_neighborhood{expiry_ms};
    GlobalTable m_global;
    EnvironmentTable m_environment;
    std::size_t m_refresh_cursor = 0;            ///< Stored entry the next refresh looks at first.
    std::optional<std::uint64_t> m_next_refresh; ///< Local time of the next refresh of stored values.
    bool m_forward_global = true;                ///< Which table passes on first next time.

    const Member* find_member(std::uint32_t owner) const {
        for (const auto& member : m_run.roster) {
            if (member.owner == owner)
                return &member;
        }

        return nullptr;
    }

    std::optional<Lattice> lattice(std::uint32_t code) const {
        for (const auto& entry : m_lattices) {
            if (entry.code == code)
                return entry.lattice;
        }

        return std::nullopt;
    }

    bool environment_code(std::uint32_t code) const {
        return std::any_of(m_run.environment.begin(), m_run.environment.end(),
                           [&](const auto& entry) { return entry.key == code; });
    }

    /// Fields belong to the owner's class; a neighborhood comes from the owner's own resident.
    bool acceptable(const PublicationFrame& frame, const Member& member, std::uint64_t sender) const {
        if (frame.kind == Kind::Neighborhood && sender != member.mac)
            return false;

        for (const auto& entry : frame.values()) {
            const auto ok = frame.kind == Kind::Environment ? environment_code(entry.code)
                                                            : !member.class_id || entry.code >> 16 == member.class_id;

            if (!ok)
                return false;
        }

        return true;
    }

    Publisher* own_source(std::uint32_t owner) {
        for (auto& publisher : m_sources) {
            if (publisher.source.owner == owner && publisher.source.own)
                return &publisher;
        }

        return nullptr;
    }

    const Publisher* own_source(std::uint32_t owner) const {
        return const_cast<PublicationTraffic*>(this)->own_source(owner);
    }

    /// One of this resident's own values, read from its history.
    std::optional<Value> live(std::uint32_t owner, std::uint32_t code, Kind kind) const {
        const auto* publisher = own_source(owner);

        if (!publisher)
            return std::nullopt;

        for (const auto& field : publisher->source.fields) {
            if (field.code == code && field.kind == kind)
                return Value{.value = read(*publisher->source.history, field),
                             .revision = publisher->source.history->replica().publication_revision()};
        }

        return std::nullopt;
    }

    template <class Table>
    static std::optional<Value> stored(const Table& table, std::uint32_t owner, std::uint32_t code,
                                       std::uint64_t local_ms) {
        if (const auto* entry = table.find(owner, code, local_ms))
            return Value{.value = entry->value, .revision = entry->revision};

        return std::nullopt;
    }

    static std::uint32_t read(const OwnerSession& history, const Field& field) {
        const auto& replica = history.replica();

        if (!field.target)
            return replica.view()[field.index];

        if (field.kind != Kind::Environment)
            return replica.stable_value(field.index).value_or(0);

        // A component excludes the start value and other histories; it sums both writers of this history.
        std::uint64_t sum = 0;

        for (Origin origin = 0; origin < 2; ++origin)
            sum += replica.stable_component(field.index, origin).value_or(0);

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

    template <class Merge> void count(Merge merge) {
        if (merge == Merge::Refused)
            ++_refused;
    }

    /**
     * Joins a stored kind: news is passed on once and an older frame is answered. An equal one only postpones this
     * resident's refresh of it: the neighbour who sent it may not reach everyone this resident reaches, so it does not
     * cancel passing news on.
     */
    template <class Table> void join(Table& table, const PublicationFrame& frame, std::uint64_t local_ms) {
        using Merge = typename Table::Merge;

        for (const auto& item : frame.values()) {
            const auto merge = table.merge(frame.owner, item.code, item.value, frame.revision, local_ms);
            count(merge);

            if (merge == Merge::Refused)
                continue;

            if (merge != Merge::Same)
                table.find(frame.owner, item.code, local_ms)->pending = true;
        }
    }

    /// Notes changes of this resident's own values and joins its histories' environment components.
    void read_sources(std::uint64_t local_ms) {
        for (auto& publisher : m_sources) {
            const auto& source = publisher.source;
            const auto revision = source.history->replica().publication_revision();

            // A view still being rebuilt is read once it is complete; reading it now would execute the whole
            // rebuild outside the history's per-poll budget.
            const bool settled = source.history->replica().current();

            for (const auto kind : {Kind::Neighborhood, Kind::Global}) {
                auto& outbox = publisher.outbox[kind == Kind::Global];

                if (!source.own || !settled)
                    continue;

                const auto current = digest(source, kind);

                if (current == outbox.digest)
                    continue;

                outbox.digest = current;
                outbox.revision = revision;
                outbox.dirty = true;
                outbox.cursor = 0;
            }

            for (const auto& field : source.fields) {
                if (field.kind != Kind::Environment)
                    continue;

                const auto value = read(*source.history, field);

                if (!value)
                    continue;

                const auto merge = m_environment.merge(source.owner, field.code, value, 0, local_ms);
                count(merge);

                if (merge == EnvironmentTable::Merge::Learned)
                    m_environment.find(source.owner, field.code, local_ms)->pending = true;
            }
        }
    }

    /// FNV-1a over the codes and values of one kind; a change marks the group for sending.
    static std::uint32_t digest(const Source& source, Kind kind) {
        std::uint32_t value = 0x811c9dc5u;
        bool any = false;

        for (const auto& field : source.fields) {
            if (field.kind != kind)
                continue;

            any = true;

            for (const auto word : {field.code, read(*source.history, field)}) {
                for (unsigned shift = 0; shift < 32; shift += 8)
                    value = (value ^ ((word >> shift) & 0xff)) * 0x01000193u;
            }
        }

        return any ? value : 0;
    }

    /**
     * This resident's own neighborhood and global values: `changed` sends groups whose values changed; otherwise
     * neighborhood values are advertised every `advertise_ms` and global ones republished every `refresh_ms`.
     */
    std::optional<std::size_t> publish(std::uint64_t local_ms, std::span<std::uint8_t> output, bool changed) {
        for (auto& publisher : m_sources) {
            // Own values wait while the view is being rebuilt, as in `read_sources`.
            if (!publisher.source.own || !publisher.source.history->replica().current())
                continue;

            for (const auto kind : {Kind::Neighborhood, Kind::Global}) {
                auto& outbox = publisher.outbox[kind == Kind::Global];
                const auto period = kind == Kind::Global ? refresh_ms : advertise_ms;
                const auto due = changed ? outbox.dirty : !outbox.sent || local_ms - *outbox.sent >= period;

                if (!outbox.digest || !due)
                    continue;

                if (const auto sent = send_own(publisher, kind, local_ms, output)) {
                    ++_sent;
                    return sent;
                }
            }
        }

        return std::nullopt;
    }

    std::optional<std::size_t> send_own(Publisher& publisher, Kind kind, std::uint64_t local_ms,
                                        std::span<std::uint8_t> output) {
        const auto& source = publisher.source;
        auto& outbox = publisher.outbox[kind == Kind::Global];
        PublicationFrame frame{.kind = kind,
                               .epoch = m_run.epoch,
                               .owner = source.owner,
                               .revision = source.history->replica().publication_revision()};
        std::size_t seen = 0;
        std::size_t next = 0;

        for (const auto& field : source.fields) {
            if (field.kind != kind)
                continue;

            if (seen++ < outbox.cursor)
                continue;

            if (frame.count == PublicationFrame::max_entries) {
                next = seen - 1;
                break;
            }

            frame.entries[frame.count++] = {.code = field.code, .value = read(*source.history, field)};
        }

        const auto bytes = frame.encode(output);

        if (!bytes)
            return std::nullopt;

        // The group is clean once its last frame went out.
        outbox.cursor = next;
        outbox.dirty = outbox.dirty && next != 0;
        outbox.sent = local_ms;
        return bytes;
    }

    /// Stored global values and environment components that were new to this resident, or newer than a neighbour's.
    std::optional<std::size_t> forward(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        for (const bool global : {m_forward_global, !m_forward_global}) {
            const auto sent = global ? send_stored(m_global, Kind::Global, local_ms, output, true)
                                     : send_stored(m_environment, Kind::Environment, local_ms, output, true);

            if (sent) {
                m_forward_global = !global;
                ++_forwarded;
                return sent;
            }
        }

        return std::nullopt;
    }

    /// Every `refresh_ms`, one owner's stored values that no neighbour has confirmed lately, in turn.
    std::optional<std::size_t> refresh(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (m_next_refresh && local_ms < *m_next_refresh)
            return std::nullopt;

        m_next_refresh = local_ms + refresh_ms;
        constexpr auto slots = global_slots + environment_slots;

        for (std::size_t offset = 0; offset < slots; ++offset) {
            const auto index = (m_refresh_cursor + offset) % slots;
            const bool global = index < global_slots;
            const auto& entry = global ? m_global.entries()[index] : m_environment.entries()[index - global_slots];
            const auto quiet = static_cast<std::uint32_t>(local_ms) - entry.heard >= refresh_ms;

            if (!entry.owner || !quiet)
                continue;

            m_refresh_cursor = (index + 1) % slots;
            const auto sent = global
                                  ? send_stored(m_global, Kind::Global, local_ms, output, false, entry.owner)
                                  : send_stored(m_environment, Kind::Environment, local_ms, output, false, entry.owner);

            if (sent) {
                ++_forwarded;
                return sent;
            }
        }

        return std::nullopt;
    }

    /**
     * One frame of stored entries of one owner at one revision: the first pending entry's owner when `pending`,
     * otherwise `owner`'s. The entries sent count as heard now.
     */
    template <class Table>
    std::optional<std::size_t> send_stored(Table& table, Kind kind, std::uint64_t local_ms,
                                           std::span<std::uint8_t> output, bool pending, std::uint32_t owner = 0) {
        const typename Table::Entry* first = nullptr;

        for (const auto& entry : table.entries()) {
            if (entry.owner && (pending ? entry.pending : entry.owner == owner)) {
                first = &entry;
                break;
            }
        }

        if (!first)
            return std::nullopt;

        PublicationFrame frame{.kind = kind, .epoch = m_run.epoch, .owner = first->owner, .revision = first->revision};
        std::array<typename Table::Entry*, PublicationFrame::max_entries> chosen{};

        for (auto& entry : table.entries()) {
            if (frame.count == PublicationFrame::max_entries)
                break;

            if (entry.owner != frame.owner || entry.revision != frame.revision || (pending && !entry.pending))
                continue;

            chosen[frame.count] = &entry;
            frame.entries[frame.count++] = {.code = entry.code, .value = entry.value};
        }

        std::sort(frame.entries.begin(), frame.entries.begin() + frame.count,
                  [](const auto& a, const auto& b) { return a.code < b.code; });
        const auto bytes = frame.encode(output);

        if (!bytes)
            return std::nullopt;

        for (auto* entry : std::span(chosen).first(frame.count)) {
            entry->pending = false;
            entry->heard = static_cast<std::uint32_t>(local_ms);
        }

        return bytes;
    }
};

} // namespace bricks::tet::bayou
