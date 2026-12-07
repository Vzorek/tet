#pragma once

#include "bricks/tet/bayou/history_router.hpp"
#include "bricks/tet/package.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief One publication frame: one owner's values of one scope at one revision, as one block.
 *
 * A global frame's block is the owner's class's global values, with the owner's game time when it published them; an
 * environment frame's is one history's components of every environment field. The package lists both layouts
 * (`PackageIndex::published`, codes ascending, each value at its width); the block runs to the frame's end with no code,
 * width or count. A resident without the package keeps and passes frames on whole, by owner, kind and revision
 * (tet/docs/publications.md#frames).
 */
struct PublicationFrame {
    enum class Kind : std::uint8_t { Global = 2, Environment = 3 };

    static constexpr std::uint8_t tag = 0xbc;

    Kind kind = Kind::Global;
    std::uint32_t epoch = 0;
    std::uint32_t owner = 0;
    std::uint32_t revision = 0;
    std::uint32_t time = 0; ///< A global frame's: the owner's game time when it published; otherwise 0.
    std::span<const std::uint8_t> block{};

    std::optional<std::size_t> encode(std::span<std::uint8_t> output) const {
        detail::PacketWriter writer(output.first(std::min(output.size(), link_datagram_bytes)));

        if (owner == 0 || (kind != Kind::Global && kind != Kind::Environment))
            return std::nullopt;

        const auto fits = writer.byte(tag) && writer.byte(static_cast<std::uint8_t>(kind)) && writer.number(epoch) &&
                          writer.number(owner) && writer.number(revision) &&
                          (kind != Kind::Global || writer.number(time)) && writer.bytes(block);
        return fits ? std::optional(writer.size()) : std::nullopt;
    }

    /// Empty for another tag, an unknown kind or owner 0. The block is a view of `bytes`.
    static std::optional<PublicationFrame> decode(std::span<const std::uint8_t> bytes) {
        PublicationFrame frame;
        detail::PacketReader reader(bytes);
        std::uint8_t first = 0;
        std::uint8_t kind = 0;

        if (!reader.byte(first) || first != tag || !reader.byte(kind) || !reader.number(frame.epoch) ||
            !reader.number(frame.owner) || !reader.number(frame.revision))
            return std::nullopt;

        frame.kind = static_cast<Kind>(kind);

        if ((frame.kind != Kind::Global && frame.kind != Kind::Environment) || frame.owner == 0 ||
            (frame.kind == Kind::Global && !reader.number(frame.time)))
            return std::nullopt;

        frame.block = reader.rest();
        return frame;
    }
};

/**
 * @brief Publications of a run: a traffic class of `HistoryRouter` that spreads scoped field values between residents.
 *
 * - **Global:** a resident publishes its own global fields when they change and every `refresh_ms`, with its history's
 *   publication revision. Every resident keeps the latest frame of each owner and passes on what was new to it, so
 *   values cross several hops and walking residents. The larger revision wins (monotonic fields grow with it).
 * - **Environment:** each history's components of the environment fields spread the same way, at the history's
 *   committed count, so that the owner's and the full root's copies of one history order alike. A field's value is the
 *   session's start value joined with every history's component.
 *
 * In the default mode of a full root the root publishes every device's committed global values instead, at the number
 * of the device's newest record it committed (`Values`), and devices publish none.
 *
 * Frames are kept and passed on as they were heard; only a resident with the package reads values from them
 * (`Run::layout`). Neighborhood values are not publications: they travel on each device's advertisement
 * (`partial::StateCarrier`), under either kind of root. Frames go to neighbours only. Time is the resident's local
 * clock. See tet/docs/publications.md.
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
        Placement place{};                  ///< For a scalar: where it lies in the state bytes.
    };

    /// A member of the run.
    struct Member {
        std::uint32_t owner = 0;
        std::uint64_t mac = 0;
        std::uint32_t class_id = 0;
    };

    /**
     * What a source publishes: one history's values under Bayou (`FullRun`), or in the default mode of a full root the
     * root's committed values of one device (`partial::RootViews`) or of its own play.
     */
    class Values {
      public:
        virtual ~Values() = default;

        /// Whether the values may be read now: a history's view being rebuilt is read once it is complete.
        virtual bool current() const {
            return true;
        }

        /// The revision its global values are published at.
        virtual std::uint32_t revision() const = 0;

        /// The committed count its environment components are read at.
        virtual std::uint32_t committed() const {
            return 0;
        }

        virtual std::uint64_t value(const Field& field) const = 0;

        /// Whether its global values at `revision()` are news though they equal those published at revision `sent`.
        virtual bool news(std::uint32_t) const {
            return false;
        }
    };

    /**
     * An owner this resident publishes from. A resident publishes its own history; the full root publishes every
     * owner's environment components as well, as it holds all their histories, and in the default mode every device's
     * committed global values.
     */
    struct Source {
        std::uint32_t owner = 0;
        const Values* values = nullptr;
        std::vector<Field> fields{};
        bool own = false; ///< Its global fields are published too, as this resident's own.
    };

    struct Run {
        std::uint32_t epoch = 0;
        std::vector<Member> roster{};
        std::vector<SetupEntry> environment{}; ///< Start values the root resolved, by field code.
        /// The package's published values, the blocks' layout; empty on a resident without the game.
        std::vector<PackageIndex::Published> layout{};
        /// This resident's game time at a local time, stamped on the global values it publishes; none stamps 0.
        std::function<std::uint32_t(std::uint64_t local_ms)> game_time{};
    };

    /**
     * A published value and the publisher's revision it was read at; a global value also carries the owner's game
     * time when it published it, 0 for this resident's own.
     */
    struct Value {
        std::uint64_t value = 0;
        std::uint32_t revision = 0;
        std::uint32_t time = 0;
        bool operator==(const Value&) const = default;
    };

    static constexpr std::size_t slots = 128; ///< Frames kept: one per owner and kind.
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
        m_stored.clear();
        m_cursor = 0;
        m_next_refresh.reset();
    }

    /// A member of the run, also one that joins mid-run.
    void join(Member member) {
        m_run.roster.push_back(member);
    }

    /// Adds a history to publish from; it must outlive the run.
    void add(Source source) {
        for (const auto& field : source.fields) {
            if (field.kind == Kind::Environment && !lattice(field.code))
                m_lattices.push_back({.code = field.code, .lattice = field.lattice});
        }

        m_sources.push_back({.source = std::move(source)});
    }

    /// The latest global value of `owner`'s field this resident knows.
    std::optional<Value> global(std::uint32_t owner, std::uint32_t code) const {
        if (const auto* publisher = own_source(owner)) {
            for (const auto& field : publisher->source.fields) {
                if (field.code == code && field.kind == Kind::Global)
                    return Value{.value = publisher->source.values->value(field),
                                 .revision = publisher->source.values->revision()};
            }

            return std::nullopt;
        }

        const auto* member = find_member(owner);
        const auto frame = member && code >> 16 == member->class_id ? kept(owner, Kind::Global) : std::nullopt;
        const auto value = frame ? value_at(*frame, code) : std::nullopt;

        if (!value)
            return std::nullopt;

        return Value{.value = *value, .revision = frame->revision, .time = frame->time};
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

        for (const auto& stored : m_stored) {
            if (stored.kind == Kind::Environment)
                sum += component(stored.owner, code).value_or(0);
        }

        if (*kind == Lattice::Flag)
            return sum ? 1 : 0;

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

    /// The environment component of one owner's history this resident knows, or nothing.
    std::optional<std::uint32_t> component(std::uint32_t owner, std::uint32_t code) const {
        const auto frame = kept(owner, Kind::Environment);
        const auto value = frame ? value_at(*frame, code) : std::nullopt;

        // A component is at most a u32 (`read`).
        return value ? std::optional(static_cast<std::uint32_t>(*value)) : std::nullopt;
    }

    bool receive(std::uint64_t, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) override {
        if (bytes.empty() || bytes[0] != PublicationFrame::tag)
            return false;

        const auto frame = PublicationFrame::decode(bytes);

        if (!m_open || !frame || frame->epoch != m_run.epoch)
            return true;

        if (!find_member(frame->owner)) {
            ++_rejected;
            return true;
        }

        ++_received;

        // A neighbour holds an older view of this resident's own values: publish them again.
        if (auto* own = own_source(frame->owner); own && frame->kind == Kind::Global) {
            if (frame->revision < own->source.values->revision())
                own->outbox.dirty = true;

            return true;
        }

        keep(*frame, bytes, local_ms);
        return true;
    }

    /// Own changed values first, then frames learnt from others, then refreshes.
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

    std::size_t _sent = 0;      ///< Frames of this resident's own global values.
    std::size_t _forwarded = 0; ///< Frames kept from others or of environment components, passed on or refreshed.
    std::size_t _received = 0;  ///< Frames accepted.
    std::size_t _rejected = 0;  ///< Frames of owners not in the setup.
    std::size_t _refused = 0;   ///< Frames dropped because all `slots` were taken.

  private:
    /// This resident's own global values as last read, and when they were last sent.
    struct Outbox {
        std::vector<std::uint8_t> block{};
        std::optional<std::uint64_t> sent{};
        std::uint32_t revision = 0; ///< The revision last sent.
        bool dirty = true;
    };

    struct Publisher {
        Source source;
        Outbox outbox{};
        std::uint32_t environment_read = 0; ///< The committed count its environment components were last read at.
    };

    struct EnvironmentLattice {
        std::uint32_t code;
        Lattice lattice;
    };

    /// The latest frame of one owner and kind, as heard.
    struct Stored {
        std::uint32_t owner = 0;
        Kind kind = Kind::Global;
        std::uint32_t revision = 0;
        std::uint32_t heard = 0; ///< Local time it was last learnt, confirmed by a neighbour or sent, modulo 2^32.
        bool pending = false;    ///< Learnt or found newer than a neighbour's: pass it on.
        std::vector<std::uint8_t> bytes{};
    };

    Run m_run{};
    bool m_open = false;
    std::vector<Publisher> m_sources;
    std::vector<EnvironmentLattice> m_lattices;
    std::vector<Stored> m_stored;
    std::vector<std::uint8_t> m_block;           ///< Scratch for a block being read from a history.
    std::size_t m_cursor = 0;                    ///< Stored frame the next forward or refresh looks at first.
    std::optional<std::uint64_t> m_next_refresh; ///< Local time of the next refresh of stored frames.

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

    /// Whether published value `code` is in a block of `kind`: the environment's, or class `class_id`'s globals.
    bool in_block(std::uint32_t code, Kind kind, std::uint32_t class_id) const {
        return environment_code(code) ? kind == Kind::Environment : kind == Kind::Global && code >> 16 == class_id;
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

    Stored* find(std::uint32_t owner, Kind kind) {
        const auto at = std::find_if(m_stored.begin(), m_stored.end(),
                                     [&](const Stored& stored) { return stored.owner == owner && stored.kind == kind; });
        return at == m_stored.end() ? nullptr : &*at;
    }

    /// The frame of `owner` and `kind` this resident keeps, decoded.
    std::optional<PublicationFrame> kept(std::uint32_t owner, Kind kind) const {
        const auto* stored = const_cast<PublicationTraffic*>(this)->find(owner, kind);
        return stored ? PublicationFrame::decode(stored->bytes) : std::nullopt;
    }

    /// Value `code` in `frame`'s block, at the package's layout; nothing if the block is not the layout's size.
    std::optional<std::uint64_t> value_at(const PublicationFrame& frame, std::uint32_t code) const {
        std::uint16_t offset = 0;
        std::optional<Placement> at;

        for (const auto& value : m_run.layout) {
            if (!in_block(value.code, frame.kind, code >> 16))
                continue;

            if (value.code == code)
                at = Placement{.offset = offset, .width = value.width};

            offset = static_cast<std::uint16_t>(offset + value.width);
        }

        if (!at || offset != frame.block.size())
            return std::nullopt;

        return load_value(frame.block, *at);
    }

    /// `source`'s block of `kind` into `m_block`: each value the package lists for it, 0 for one the history lacks.
    void read_block(const Source& source, Kind kind) {
        const auto* member = find_member(source.owner);
        m_block.clear();

        for (const auto& value : m_run.layout) {
            if (!member || !in_block(value.code, kind, member->class_id))
                continue;

            const auto field = std::find_if(source.fields.begin(), source.fields.end(),
                                            [&](const Field& item) { return item.code == value.code; });
            const auto at = static_cast<std::uint16_t>(m_block.size());
            m_block.resize(at + value.width);
            store_value(m_block, {.offset = at, .width = value.width},
                        field == source.fields.end() ? 0 : source.values->value(*field));
        }
    }

    /**
     * Keeps a frame newer than the one of its owner and kind: it is passed on once. An older one is answered. An equal
     * one replaces the kept one, as its game time at publishing may be later, and only postpones this resident's
     * refresh of it: the neighbour who sent it may not reach everyone this resident reaches, so it does not cancel
     * passing news on.
     */
    void keep(const PublicationFrame& frame, std::span<const std::uint8_t> bytes, std::uint64_t local_ms) {
        const auto now = static_cast<std::uint32_t>(local_ms);
        auto* stored = find(frame.owner, frame.kind);

        if (stored && frame.revision < stored->revision) {
            stored->pending = true;
            return;
        }

        if (stored && frame.revision == stored->revision) {
            stored->heard = now;
            stored->bytes.assign(bytes.begin(), bytes.end());
            return;
        }

        if (!stored && m_stored.size() == slots) {
            ++_refused;
            return;
        }

        if (!stored)
            stored = &m_stored.emplace_back(Stored{.owner = frame.owner, .kind = frame.kind});

        stored->revision = frame.revision;
        stored->heard = now;
        stored->pending = true;
        stored->bytes.assign(bytes.begin(), bytes.end());
    }

    /// Notes changes of this resident's own global values and keeps its histories' environment components.
    void read_sources(std::uint64_t local_ms) {
        for (auto& publisher : m_sources) {
            const auto& source = publisher.source;
            const auto& values = *source.values;

            // A view still being rebuilt is read once it is complete; reading it now would execute the whole rebuild
            // outside the history's per-poll budget.
            if (source.own && values.current()) {
                read_block(source, Kind::Global);

                if (m_block != publisher.outbox.block || values.news(publisher.outbox.revision)) {
                    publisher.outbox.block = m_block;
                    publisher.outbox.dirty = true;
                }
            }

            const auto* stored = find(source.owner, Kind::Environment);
            const auto revision = values.committed();
            const auto publishes = std::any_of(source.fields.begin(), source.fields.end(),
                                               [](const Field& field) { return field.kind == Kind::Environment; });

            if (!publishes || revision <= publisher.environment_read || (stored && stored->revision >= revision))
                continue;

            publisher.environment_read = revision;
            read_block(source, Kind::Environment);

            // Only changed components are news: most commits change none, and no frame reads as all zero.
            if (stored ? std::ranges::equal(PublicationFrame::decode(stored->bytes)->block, m_block)
                       : std::ranges::all_of(m_block, [](std::uint8_t byte) { return byte == 0; }))
                continue;
            std::array<std::uint8_t, link_datagram_bytes> bytes{};
            const PublicationFrame frame{
                .kind = Kind::Environment, .epoch = m_run.epoch, .owner = source.owner, .revision = revision, .block = m_block};

            if (const auto size = frame.encode(bytes))
                keep(frame, std::span(bytes).first(*size), local_ms);
        }
    }

    /// This resident's own global values: `changed` sends them when they changed; otherwise they are republished every
    /// `refresh_ms`.
    std::optional<std::size_t> publish(std::uint64_t local_ms, std::span<std::uint8_t> output, bool changed) {
        for (auto& publisher : m_sources) {
            const auto& source = publisher.source;
            auto& outbox = publisher.outbox;
            const auto due = changed ? outbox.dirty : !outbox.sent || local_ms - *outbox.sent >= refresh_ms;

            // Own values wait while the view is being rebuilt, as in `read_sources`.
            if (!source.own || !source.values->current() || outbox.block.empty() || !due)
                continue;

            const PublicationFrame frame{.kind = Kind::Global,
                                         .epoch = m_run.epoch,
                                         .owner = source.owner,
                                         .revision = source.values->revision(),
                                         .time = m_run.game_time ? m_run.game_time(local_ms) : 0,
                                         .block = outbox.block};

            if (const auto bytes = frame.encode(output)) {
                outbox.dirty = false;
                outbox.sent = local_ms;
                outbox.revision = frame.revision;
                ++_sent;
                return bytes;
            }
        }

        return std::nullopt;
    }

    /// A kept frame that was new to this resident, or newer than a neighbour's.
    std::optional<std::size_t> forward(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        return send([](const Stored& stored, std::uint32_t) { return stored.pending; }, local_ms, output);
    }

    /// Every `refresh_ms`, one kept frame that no neighbour has confirmed lately, in turn.
    std::optional<std::size_t> refresh(std::uint64_t local_ms, std::span<std::uint8_t> output) {
        if (m_next_refresh && local_ms < *m_next_refresh)
            return std::nullopt;

        m_next_refresh = local_ms + refresh_ms;
        return send([](const Stored& stored, std::uint32_t now) { return now - stored.heard >= refresh_ms; }, local_ms,
                    output);
    }

    /// The first kept frame from the cursor on that `due` picks, as it was heard; it counts as heard now.
    template <class Due>
    std::optional<std::size_t> send(Due&& due, std::uint64_t local_ms, std::span<std::uint8_t> output) {
        const auto now = static_cast<std::uint32_t>(local_ms);

        for (std::size_t offset = 0; offset < m_stored.size(); ++offset) {
            const auto index = (m_cursor + offset) % m_stored.size();
            auto& stored = m_stored[index];

            if (!due(stored, now) || stored.bytes.size() > output.size())
                continue;

            std::ranges::copy(stored.bytes, output.begin());
            stored.pending = false;
            stored.heard = now;
            m_cursor = (index + 1) % m_stored.size();
            ++_forwarded;
            return stored.bytes.size();
        }

        return std::nullopt;
    }
};

/// A history's values as its publications read them: its view, its stable ledger and its revisions.
class HistoryValues final : public PublicationTraffic::Values {
  public:
    explicit HistoryValues(const OwnerSession& history) : m_history(history) {}

    bool current() const override {
        return m_history.replica().current();
    }

    std::uint32_t revision() const override {
        return m_history.replica().publication_revision();
    }

    std::uint32_t committed() const override {
        return m_history.replica().committed_count();
    }

    std::uint64_t value(const PublicationTraffic::Field& field) const override {
        const auto& replica = m_history.replica();

        if (!field.target)
            return load_value(replica.view(), field.place);

        if (field.kind != PublicationTraffic::Kind::Environment)
            return replica.stable_value(field.index).value_or(0);

        // A component excludes the start value and other histories; it sums both writers of this history.
        std::uint64_t sum = 0;

        for (Origin origin = 0; origin < 2; ++origin)
            sum += replica.stable_component(field.index, origin).value_or(0);

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(sum, std::numeric_limits<std::uint32_t>::max()));
    }

  private:
    const OwnerSession& m_history;
};

} // namespace bricks::tet::bayou
