#pragma once

#include "bricks/chronicler.hpp"
#include "bricks/chronicler/journal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief A device's one journal: session control, the clock save and the game's records on one ring of a `Journal`
 * (`chronicler::Chronicler` on flash; see docs/storage.md).
 *
 * Each session is a Chronicler session. Control records follow "the newest wins": an `S` (session start) or `K` (control)
 * supersedes every older `S`, `K` and `I`, a `T` (clock) every older `T`, so a superseded one may be overwritten and
 * control never fills the ring. An `I` (increment) is a change of the control state since the record before it: boot
 * applies the `I` records after the newest `S` or `K` in order, so a change is stored without the whole state, and
 * once per lap of the ring the copy-forward writes the whole state again as one `K` (`compact_with`). An `M` (admission)
 * is one device's admission to the session: boot takes every `M` of the session in order, and none is overwritten within
 * its session, so admissions grow with the devices, never with a record. Game records
 * are any other kind byte; whether they may be overwritten is the game's `Records` policy (games with a partial root: never within a session; games with a full root: Bayou compaction). A record
 * of an earlier session may always be overwritten once this session's `S` is durable. Every append is `push_preserving` with
 * that one rule, so a full journal refuses the record and leaves flash unchanged. See
 * docs/storage.md.
 */
template <chronicler::Journal Log>
class BasicDeviceJournal {
  public:
    static constexpr std::uint8_t start_kind = 'S';
    static constexpr std::uint8_t control_kind = 'K';
    static constexpr std::uint8_t clock_kind = 'T';
    static constexpr std::uint8_t increment_kind = 'I';
    static constexpr std::uint8_t admission_kind = 'M';

    using Entry = typename Log::IterationEntry;
    using Handle = typename Log::EntryHandle;
    using Order = typename Log::IterationOrder;

    /// Which of the game's records the ring may overwrite.
    class Records {
      public:
        virtual ~Records() = default;
        virtual bool discardable(const Entry& entry, std::span<const std::uint8_t> bytes) const = 0;
    };

    /// Opens the journal on `flash`, formatting it if it holds none, and finds the current session and its control.
    explicit BasicDeviceJournal(typename Log::Partition flash)
        : m_flash(flash), m_sectors(Log::data_sector_count(flash)) {
        auto any = Log::load(flash, 0, false);

        if (!any)
            any.emplace(Log::create(flash, 0, false));

        // The newest control record across all sessions names the current session's session.
        std::optional<std::uint8_t> session;
        any->iterate(
            [](const Entry& entry, std::span<const std::uint8_t> bytes, void* raw) {
                auto& found = *static_cast<std::optional<std::uint8_t>*>(raw);

                if (!bytes.empty() && (bytes[0] == start_kind || bytes[0] == control_kind)) {
                    found = entry.session_id;
                    return false;
                }

                return true;
            },
            &session, Log::IterationScope::AllSessions, Order::NewestFirst);

        m_session = session.value_or(0);
        any.reset();
        m_log.emplace(std::move(*Log::load(flash, m_session, session.has_value())));
        scan();
    }

    BasicDeviceJournal(const BasicDeviceJournal&) = delete;
    BasicDeviceJournal& operator=(const BasicDeviceJournal&) = delete;

    /// The newest `S` or `K` payload (after its kind byte), if the journal has ever held control.
    const std::optional<std::vector<std::uint8_t>>& control() const {
        return m_control;
    }

    /// The payloads of the `I` records after `control()`, oldest first, as boot found them; moved out once.
    std::vector<std::vector<std::uint8_t>> take_increments() {
        return std::exchange(m_increments, {});
    }

    /// The payloads of this session's `M` records, oldest first, as boot found them; moved out once.
    std::vector<std::vector<std::uint8_t>> take_admissions() {
        return std::exchange(m_admissions, {});
    }

    /// How to write the whole current control state, which the copy-forward stores as a `K` in place of the live `S`
    /// or `K` and the `I` records after it. Needed before `store_increment`.
    void compact_with(std::function<std::vector<std::uint8_t>()> compact) {
        m_compact = std::move(compact);
    }

    /// The newest clock save of this session.
    std::optional<std::uint64_t> clock() const {
        return m_clock;
    }

    /// Whether the current session's `S` is in this journal (false before the first session).
    bool started() const {
        return m_started;
    }

    /**
     * Starts a new session: its `S` record with `control` is the first record of a new session; only once it is durable
     * are the previous session's records released. False if the ring has no room for it: the previous session then stays
     * open, its records, control and policy as they were. The session number is Chronicler's 8 bits: records still in
     * the ring from 256 sessions earlier on the same device could be taken for the new session's (docs/storage.md).
     */
    bool start_session(std::span<const std::uint8_t> control) {
        const auto previous = m_session;
        const auto* records = m_records;
        const auto next = static_cast<std::uint8_t>(m_session + 1);
        m_previous = Kept{.session = m_session,
                          .entry_id = m_newest_control ? std::optional(m_newest_control->entry_id) : std::nullopt};
        m_log.reset();
        m_log.emplace(std::move(*Log::load(m_flash, next, false)));
        m_session = next;
        m_records = nullptr;
        m_started = false;
        m_newest_control.reset();
        m_oldest_increment.reset();
        m_increments.clear();
        m_admissions.clear();
        m_newest_clock.reset();
        m_clock.reset();

        // A refusal left flash unchanged: reopen the previous session as the constructor found it.
        if (!push_control(start_kind, control)) {
            const bool had_control = m_control.has_value();
            m_log.reset();
            m_log.emplace(std::move(*Log::load(m_flash, previous, had_control)));
            m_session = previous;
            m_records = records;
            m_control.reset();
            scan();
            m_increments.clear(); // The device's state in RAM already holds them.
            m_admissions.clear();
            return false;
        }

        m_started = true;
        m_log.reset();
        m_log.emplace(std::move(*Log::load(m_flash, m_session, true)));
        return true;
    }

    /// Stores the whole control state; supersedes every older `S`, `K` and `I`. False if the ring has no room.
    bool store_control(std::span<const std::uint8_t> control) {
        return push_control(control_kind, control);
    }

    /**
     * Stores a change of the control state as an `I`, applied after the newest `S` or `K` and every `I` before it at
     * boot. False if the ring has no room.
     * @throws std::logic_error Without `compact_with`: the copy-forward could not carry it.
     */
    bool store_increment(std::span<const std::uint8_t> change) {
        if (!m_compact)
            throw std::logic_error("control increments need a compaction");

        const auto handle = push(increment_kind, change, false, 0);

        if (!handle)
            return false;

        if (!m_oldest_increment)
            m_oldest_increment = *handle;

        refresh(*handle);
        return true;
    }

    /// Stores an admission as an `M`, kept for the whole session. False if the ring has no room.
    bool store_admission(std::span<const std::uint8_t> admission) {
        const auto handle = push(admission_kind, admission, false, 0);

        if (handle)
            refresh(*handle);

        return handle.has_value();
    }

    /// Stores the clock; supersedes every older `T`. False if the ring has no room.
    bool store_clock(std::uint64_t time) {
        std::array<std::uint8_t, 8> bytes{};

        for (std::size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = static_cast<std::uint8_t>(time >> (8 * i));

        const auto handle = push(clock_kind, bytes, false, 0);

        if (!handle)
            return false;

        m_newest_clock = *handle;
        m_clock = time;
        refresh(*handle);
        return true;
    }

    /// The game's overwrite policy for its records; without one, game records are never overwritten.
    void use(const Records* records) {
        m_records = records;
    }

    /**
     * Appends a game record (its first byte is its kind, not a control kind). `reserve` keeps room for a record of
     * that size in the sector after it. Nothing if the ring has no room: flash is unchanged.
     */
    std::optional<Handle> append(std::span<const std::uint8_t> bytes, bool should_sync = false,
                                 std::size_t reserve = 0) {
        if (bytes.empty() || control(bytes[0]))
            throw std::invalid_argument("a game record needs a game kind");

        const auto handle = m_log->push_preserving(bytes, should_sync, reserve, discard, this);

        if (handle)
            refresh(*handle);

        return handle;
    }

    /**
     * Calls `visit(entry, bytes, index)` for each game record of this session, in `order`, until it returns false.
     * `index` is the record's position in the session, oldest first and control records included: the index Chronicler's
     * `is_synced`, `mark_synced` and `get_unsynced` use.
     */
    template <class Visit> void records(Visit&& visit, Order order = Order::OldestFirst) const {
        struct Context {
            Visit* visit;
            std::size_t next;
            bool newest_first;
        } context{&visit, order == Order::OldestFirst ? 0 : m_log->size() - 1, order == Order::NewestFirst};

        m_log->iterate(
            [](const Entry& entry, std::span<const std::uint8_t> bytes, void* raw) {
                auto& ctx = *static_cast<Context*>(raw);
                const auto index = ctx.next;
                ctx.next = ctx.newest_first ? ctx.next - 1 : ctx.next + 1;

                if (bytes.empty() || control(bytes[0]))
                    return true;

                return (*ctx.visit)(entry, bytes, index);
            },
            &context, Log::IterationScope::CurrentSession, order);
    }

    /// The ring itself, for its sync flags (`mark_synced`, `get_unsynced`, the sync callback).
    Log& log() {
        return *m_log;
    }

    std::size_t max_record_size() const {
        return m_log->max_record_size() - 1;
    }

    /// About the bytes of records the ring holds: one record's room in each data sector.
    std::size_t capacity() const {
        return m_sectors * m_log->max_record_size();
    }

  private:
    typename Log::Partition m_flash;
    std::optional<Log> m_log;
    std::uint8_t m_session = 0;
    const Records* m_records = nullptr;
    bool m_started = false;
    std::optional<std::vector<std::uint8_t>> m_control;
    std::optional<std::uint64_t> m_clock;
    std::size_t m_sectors;                       ///< Data sectors in the ring.
    std::optional<Handle> m_newest_control;      ///< This session's newest `S` or `K`.
    std::optional<Handle> m_oldest_increment;    ///< This session's oldest `I` after it.
    std::vector<std::vector<std::uint8_t>> m_increments; ///< What boot found of them, until taken.
    std::vector<std::vector<std::uint8_t>> m_admissions; ///< The session's `M` records boot found, until taken.
    std::function<std::vector<std::uint8_t>()> m_compact;
    std::optional<Handle> m_newest_clock;        ///< This session's newest `T`.
    bool m_refreshing = false;

    /// The previous session's newest control record, kept until this session's `S` is durable.
    struct Kept {
        std::uint8_t session = 0;
        std::optional<std::uint32_t> entry_id;
    };

    Kept m_previous{};

    static bool control(std::uint8_t kind) {
        return kind == start_kind || kind == control_kind || kind == clock_kind || kind == increment_kind ||
               kind == admission_kind;
    }

    /// Finds this session's newest control and clock records, and the `I` records after that control, oldest first.
    void scan() {
        m_log->iterate(
            [](const Entry& entry, std::span<const std::uint8_t> bytes, void* raw) {
                auto& self = *static_cast<BasicDeviceJournal*>(raw);

                if (bytes.empty())
                    return true;

                if (bytes[0] == admission_kind)
                    self.m_admissions.emplace_back(bytes.begin() + 1, bytes.end());

                // Newest first: an `I` before the newest `S` or `K` is found is after it.
                if (bytes[0] == increment_kind && !self.m_newest_control) {
                    self.m_oldest_increment = entry.handle;
                    self.m_increments.emplace_back(bytes.begin() + 1, bytes.end());
                }

                // A session's control records come after its `S`, which a newer one may have superseded.
                if ((bytes[0] == start_kind || bytes[0] == control_kind) && !self.m_newest_control) {
                    self.m_newest_control = entry.handle;
                    self.m_control.emplace(bytes.begin() + 1, bytes.end());
                    self.m_started = true;
                }

                if (bytes[0] == clock_kind && !self.m_newest_clock && bytes.size() == 9) {
                    self.m_newest_clock = entry.handle;
                    std::uint64_t time = 0;

                    for (std::size_t i = 0; i < 8; ++i)
                        time |= std::uint64_t{bytes[1 + i]} << (8 * i);

                    self.m_clock = time;
                }

                return true;
            },
            this, Log::IterationScope::CurrentSession, Order::NewestFirst);

        std::reverse(m_increments.begin(), m_increments.end());
        std::reverse(m_admissions.begin(), m_admissions.end());
    }

    bool push_control(std::uint8_t kind, std::span<const std::uint8_t> control) {
        const auto handle = push(kind, control, false, 0);

        if (!handle)
            return false;

        m_newest_control = *handle;
        m_oldest_increment.reset();
        m_control.emplace(control.begin(), control.end());
        refresh(*handle);
        return true;
    }

    /**
     * Copy-forward: the ring reuses whole sectors in order, so a live control or clock record in one of the next two
     * sectors to be reused would block it. It is written again at the head while there is room; the old one is then
     * superseded. The live `S` or `K` and the `I` records after it go forward as one `K` of the whole state
     * (`compact_with`). At most two records, once per lap of the ring.
     */
    void refresh(const Handle& head) {
        if (m_refreshing || m_sectors < 3)
            return;

        const auto soon = [&](const std::optional<Handle>& live) {
            return live && (live->sector + m_sectors - head.sector - 1) % m_sectors < 2;
        };

        m_refreshing = true;

        // A copy: push_control replaces m_control, which the span would still point into.
        if ((soon(m_newest_control) || soon(m_oldest_increment)) && m_control) {
            const auto control = m_compact ? m_compact() : *m_control;
            push_control(control_kind, control);
        }

        if (soon(m_newest_clock) && m_clock)
            store_clock(*m_clock);

        m_refreshing = false;
    }

    std::optional<Handle> push(std::uint8_t kind, std::span<const std::uint8_t> payload, bool should_sync,
                               std::size_t reserve) {
        std::vector<std::uint8_t> bytes(1 + payload.size());
        bytes[0] = kind;
        std::copy(payload.begin(), payload.end(), bytes.begin() + 1);
        return m_log->push_preserving(bytes, should_sync, reserve, discard, this);
    }

    /// The one overwrite rule: an earlier session's record once this session started; a superseded control record; or what
    /// the game's policy releases.
    static bool discard(const Entry& entry, std::span<const std::uint8_t> bytes, void* raw) {
        const auto& self = *static_cast<const BasicDeviceJournal*>(raw);

        // An earlier session's records go once this session started; until then all but its newest control record and the
        // `I` records after it, so a full journal can still start a new session and a power cut before the new `S` keeps
        // the old control state.
        if (entry.session_id != self.m_session) {
            if (self.m_started || entry.session_id != self.m_previous.session)
                return true;

            const auto& kept = self.m_previous.entry_id;
            const bool after = kept && !bytes.empty() && bytes[0] == increment_kind && entry.handle.entry_id > *kept;
            return entry.handle.entry_id != kept && !after;
        }

        if (bytes.empty())
            return false;

        if (bytes[0] == start_kind || bytes[0] == control_kind || bytes[0] == increment_kind)
            return self.m_newest_control && entry.handle.entry_id < self.m_newest_control->entry_id;

        if (bytes[0] == clock_kind)
            return self.m_newest_clock && entry.handle.entry_id < self.m_newest_clock->entry_id;

        if (bytes[0] == admission_kind)
            return false;

        return self.m_records && self.m_records->discardable(entry, bytes);
    }
};

using DeviceJournal = BasicDeviceJournal<chronicler::Chronicler>;

} // namespace bricks::tet
