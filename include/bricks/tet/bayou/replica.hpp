#pragma once

#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/lvar/flag.hpp"
#include "bricks/tet/lvar/maximum.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <variant>

namespace bricks::tet::bayou {

enum class Result : std::uint8_t { Applied, Duplicate, Invalid, Full, Waiting, NotAuthority, JournalFault, Obsolete };
enum class StableProof : std::uint8_t { Established, Pending, Unknown };
enum class WriteResult : std::uint8_t { Accepted, Full, Fault, Waiting };

struct CommitCandidate {
    OperationId id;
    std::uint32_t timestamp;
    TimePoint first_received;
};

struct CommitContext {
    TimePoint now;
    std::optional<std::uint32_t> complete_watermark;
};

struct CommitPolicy {
    using Select = bool (*)(const CommitCandidate&, const CommitContext&, std::uint32_t);
    Select select = watermark;
    std::uint32_t timeout = 0;

    static bool watermark(const CommitCandidate& operation, const CommitContext& context, std::uint32_t) {
        return context.complete_watermark && operation.timestamp <= *context.complete_watermark;
    }

    static bool timeout_only(const CommitCandidate& operation, const CommitContext& context, std::uint32_t timeout) {
        return context.now - operation.first_received >= timeout;
    }

    static bool watermark_then_timeout(const CommitCandidate& operation, const CommitContext& context,
                                       std::uint32_t timeout) {
        return watermark(operation, context, timeout) || timeout_only(operation, context, timeout);
    }

    /// Commits every ready operation at once; for a history with a single writer, whose admission order is final.
    static bool immediate(const CommitCandidate&, const CommitContext&, std::uint32_t) {
        return true;
    }
};

template <class Payload, std::size_t Members>
using Record = std::variant<Operation<Payload, Members>, Watermark, Commit>;

/**
 * One serialized owner, fixed epoch and trusted member transport. Retains the
 * admitted history until a durable checkpoint retires an archived committed
 * prefix. Full history applies backpressure to new records.
 * Application check/apply/reconcile functions must be deterministic, pure
 * and total for every state and admitted payload produced during replay.
 */
template <class State, class Payload, std::size_t Members, std::size_t Capacity = 32, std::size_t Targets = 0,
          std::size_t SealCapacity = Capacity, class App = Application<State, Payload>>
class Replica {
    static_assert(std::is_trivially_copyable_v<State> && std::is_trivially_copyable_v<Payload>);
    static_assert(Members > 0 && Members <= 32);
    static_assert(Capacity > 0 && Capacity <= std::numeric_limits<std::uint16_t>::max());
    static_assert(Targets < no_target && SealCapacity > 0 && SealCapacity <= std::numeric_limits<std::uint16_t>::max());

  public:
    using OperationType = Operation<Payload, Members>;
    using RecordType = Record<Payload, Members>;
    using Persist = WriteResult (*)(void*, const RecordType&, TimePoint);
    /// Whether the journal would accept a record now, without writing it.
    using Room = bool (*)(void*, const RecordType&, TimePoint);

    struct Compaction {
        State committed_state{};
        std::uint32_t committed_count = 0;
        std::uint32_t publication_revision = 1;
        TimePoint now = 0;
        OperationId greatest_id{};
        std::uint32_t greatest_timestamp = 0;
        std::array<std::uint32_t, Members> retired_sequences{};
        std::array<std::uint32_t, Members> retired_timestamps{};
        std::array<Watermark, Members> seals{};
        std::array<std::optional<std::uint32_t>, Targets> stable_values{};
        std::array<std::array<std::uint32_t, Members>, Targets> stable_components{};
        // Used only by the prepared in-memory plan.
        std::uint32_t source_revision = 0;
    };
    using CanForget = bool (*)(void*, const OperationType&);
    using ArchiveLookup = bool (*)(void*, OperationId, OperationType&);
    /// Authority: whether to skip an operation in the committed history; empty while it cannot decide yet.
    using Discard = std::optional<bool> (*)(void*, const OperationType&, TimePoint now);
    /// Authority: whether an operation's tentative part fails on the committed state it is committed onto.
    using Judge = bool (*)(void*, const State&, const OperationType&, const ExecutionContext&);

    /** Bind exact historical lookup from the trusted full archive, when available. */
    void bind_archive_lookup(ArchiveLookup lookup, void* context) {
        m_archive_lookup = lookup;
        m_archive_context = context;
    }

    /**
     * Authority: decide for each operation it commits whether the committed history skips it. An undecided
     * operation waits, and so does everything ordered after it. Operations with a stable effect are never skipped.
     */
    void bind_discard(Discard discard, void* context) {
        m_discard = discard;
        m_discard_context = context;
    }

    /**
     * Authority: judge each operation it commits and does not skip, on the committed state, and mark its commit
     * `dropped` when its tentative part fails there; see tet/docs/neighborhood-interactions.md#local-effects-are-final.
     */
    void bind_judge(Judge judge, void* context) {
        m_judge = judge;
        m_judge_context = context;
    }

    /**
     * Ask the journal, before executing anything, whether it would hold an operation; it is asked with the journal
     * context given at construction. Without it a refusal is known only once the operation was executed.
     */
    void bind_room(Room room) {
        m_room = room;
    }

    Replica(Epoch<Members> epoch, Origin local, App app, std::array<Lattice, Targets> targets = {},
            CommitPolicy policy = {}, Persist persist = nullptr, void* journal = nullptr)
        : m_epoch(epoch), m_local(local), m_app(app), m_targets(targets), m_policy(policy), m_persist(persist),
          m_journal(journal), m_committed_state(app.initial), m_view(app.initial) {
        m_base.committed_state = app.initial;
        m_valid = local < Members && epoch.authority < Members && app.apply && policy.select;
        // The owner identity is the last member; either member of a root/owner roster may be the authority.
        if (app.owner_scoped && Members > 2)
            m_valid = false;

        for (std::size_t i = 0; i < Members; ++i)
            for (std::size_t j = 0; j < i; ++j)
                if (epoch.members[i] == epoch.members[j])
                    m_valid = false;

        for (std::size_t target = 0; target < Targets; ++target) {
            const auto kind = targets[target];
            if (kind != Lattice::Flag && kind != Lattice::Maximum && kind != Lattice::Counter)
                m_valid = false;

            if (kind != Lattice::Maximum)
                m_base.stable_values[target] = 0;
        }
    }

    bool valid() const {
        return m_valid;
    }

    bool ready() const {
        return m_valid && has_initial_state();
    }

    Replica(const Replica&) = delete;
    Replica& operator=(const Replica&) = delete;
    Replica(Replica&&) = delete;
    Replica& operator=(Replica&&) = delete;
    bool pristine() const {
        return m_valid && !m_live && !m_fault && !m_writing && m_size == 0 && m_seal_size == 0 && m_commit_size == 0 &&
               !has_compaction();
    }

    /** Install a resolved baseline once, before replay or live ingress. */
    bool initialize(const State& state, std::span<const std::uint32_t, Targets> values) {
        if (!pristine() || m_initialized)
            return false;

        for (std::size_t i = 0; i < Targets; ++i) {
            if (m_targets[i] == Lattice::Flag && values[i] > 1)
                return false;
        }

        for (std::size_t i = 0; i < Targets; ++i) {
            auto& target = m_ledger[i];
            m_base.stable_values[i] = values[i];
            switch (m_targets[i]) {
            case Lattice::Flag:
                if (values[i] == 1)
                    target.flag.raise();

                break;
            case Lattice::Maximum:
                target.maximum.advance_to(values[i]);
                target.present = true;
                break;
            case Lattice::Counter:
                target.counter = values[i];
                target.increment_limit = (max_word - values[i]) / Capacity;
                break;
            }
        }

        m_base.committed_state = state;
        m_app.initial = state;
        m_committed_state = state;
        m_view = state;
        m_rebuild.reset();
        m_initialized = true;
        return true;
    }

    const Epoch<Members>& epoch() const {
        return m_epoch;
    }

    Origin local_origin() const {
        return m_local;
    }

    /// The tentative view. Completes a pending rebuild first, which executes every operation it still lacks.
    const State& view() const {
        require_initial_state();
        fold(unbounded);
        return m_view;
    }

    /**
     * The view as last completed, without executing anything: equals view() unless a rebuild is pending, which lags it
     * behind commits and operations admitted out of order. For presentation that must not block.
     */
    const State& last_view() const {
        require_initial_state();
        return m_view;
    }

    /// Whether the view is complete, with no rebuild pending.
    bool current() const {
        return !m_rebuild;
    }

    /**
     * Continue a pending rebuild of the view, executing at most `budget` operations. Returns whether the view is
     * complete. See tet/docs/replication.md#cost-of-admission-and-commitment.
     */
    bool refresh(std::size_t budget) {
        require_initial_state();
        return fold(budget);
    }

    /// Operations executed against a state so far, counting each guard and action pair once. For work budgets.
    std::uint64_t executions() const {
        return m_executions;
    }

    const State& committed_view() const {
        require_initial_state();
        return m_committed_state;
    }

    std::size_t retained_operations() const {
        return m_size;
    }

    /** Owner-published view revision, reconstructed from the durable history.
     * Includes commits and seals: reconciliation can change a view without a
     * new owner operation. Valid within this fixed epoch.
     */
    std::uint32_t publication_revision() const {
        require_initial_state();
        return m_base.publication_revision + static_cast<std::uint32_t>(m_admission_size);
    }

    const OperationType* operation(OperationId id) const {
        const auto index = find(id, m_size);
        return index ? &m_records[*index].operation : nullptr;
    }

    /// An operation retained here or, once retired, in the trusted full archive.
    bool find_operation(OperationId id, OperationType& out) const {
        if (const auto* retained = operation(id)) {
            out = *retained;
            return true;
        }

        return lookup_retired(id, out);
    }

    /// Whether an operation is committed. Compaction retires only the committed prefix, so a retired one is.
    bool is_committed(OperationId id) const {
        if (retired(id))
            return true;

        const auto index = find(id, m_size);
        return index && m_records[*index].committed;
    }

    std::optional<OperationId> committed_id(std::uint32_t position) const {
        if (position < compacted_count() || position >= committed_count())
            return std::nullopt;

        return m_records[m_commits[position - compacted_count()]].operation.id;
    }

    std::optional<Commit> committed(std::uint32_t position) const {
        if (position < compacted_count() || position >= committed_count())
            return std::nullopt;

        const auto& entry = m_records[m_commits[position - compacted_count()]];
        return Commit{
            .position = position, .id = entry.operation.id, .discarded = entry.discarded, .dropped = entry.dropped};
    }

    /// Whether a retained operation was committed as skipped.
    bool discarded(OperationId id) const {
        const auto index = find(id, m_size);
        return index && m_records[*index].discarded;
    }

    std::optional<Watermark> latest_seal(Origin origin) const {
        if (origin >= Members)
            return std::nullopt;

        std::optional<Watermark> latest;
        if (m_base.seals[origin].timestamp != 0)
            latest = m_base.seals[origin];

        for (std::size_t i = 0; i < m_seal_size; ++i)
            if (m_seals[i].origin == origin && (!latest || latest->timestamp < m_seals[i].timestamp))
                latest = m_seals[i];

        return latest;
    }

    Progress<Members> progress() const {
        Progress<Members> result{};
        result.committed = committed_count();
        result.received = m_base.retired_sequences;
        for (std::size_t i = 0; i < Members; ++i) {
            const auto origin = static_cast<Origin>(i);
            while (result.received[i] != max_word &&
                   find(OperationId{.origin = origin, .sequence = result.received[i] + 1}, m_size))
                ++result.received[i];

            if (const auto seal = latest_seal(origin))
                result.sealed[i] = seal->timestamp;
        }

        return result;
    }

    /** Exact proof from retained operations or the trusted full archive. */
    StableProof stable_proof(OperationId id) const {
        const auto index = find(id, m_size);
        if (index)
            return m_records[*index].stable ? StableProof::Established : StableProof::Pending;

        OperationType archived;
        if (!lookup_retired(id, archived))
            return StableProof::Unknown;

        // Unresolved stable contributions cannot be retired.
        return archived.stable.authorization == Authorization::None ? StableProof::Pending : StableProof::Established;
    }

    bool stable_has(OperationId id) const {
        return stable_proof(id) == StableProof::Established;
    }

    std::optional<std::uint32_t> stable_value(Target target) const {
        require_initial_state();
        if (target >= Targets)
            return std::nullopt;

        const auto kind = m_targets[target];
        if (kind == Lattice::Flag)
            return m_ledger[target].flag.raised() == lvar::Observation::Established ? 1 : 0;

        if (kind == Lattice::Counter)
            return m_ledger[target].counter;

        if (m_ledger[target].present)
            return static_cast<std::uint32_t>(m_ledger[target].maximum._value);

        return std::nullopt;
    }

    /** Cumulative admitted contributions of one writer, excluding setup.
     * Reconstructible from the journal; suitable for idempotent environment
     * publication. Never publish stable_value() as a per-writer component:
     * it also includes the shared baseline and other writers.
     */
    std::optional<std::uint32_t> stable_component(Target target, Origin writer) const {
        require_initial_state();
        if (target >= Targets || writer >= Members)
            return std::nullopt;

        auto value = m_base.stable_components[target][writer];
        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& item = m_records[i];
            const auto& effect = item.operation.stable;
            if (!item.stable || effect.target != target || item.operation.id.origin != writer)
                continue;

            if (m_targets[target] == Lattice::Counter)
                value += effect.value;
            else
                value = std::max(value, effect.value);
        }

        return value;
    }

    Result submit(const Payload& payload, TimePoint now, StableContribution stable = {},
                  OperationId* accepted = nullptr) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        OperationType operation{};
        operation.payload = payload;
        operation.stable = stable;
        if (m_app.resolve_stable) {
            const auto descriptor = m_app.resolve_stable(payload);
            if (!descriptor || (stable != StableContribution{} && stable != *descriptor))
                return Result::Invalid;

            operation.stable = *descriptor;
        }

        operation.dependencies = m_base.retired_sequences;
        operation.timestamp = *std::max_element(m_base.retired_timestamps.begin(), m_base.retired_timestamps.end());
        if (const auto own = latest_seal(m_local))
            operation.timestamp = std::max(operation.timestamp, own->timestamp);

        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& item = m_records[i];
            if (!item.ready)
                continue;

            const auto& known = item.operation;
            operation.dependencies[known.id.origin] =
                std::max(operation.dependencies[known.id.origin], known.id.sequence);
            operation.timestamp = std::max(operation.timestamp, known.timestamp);
        }

        if (operation.timestamp == max_word || operation.dependencies[m_local] == max_word)
            return Result::Full;

        operation.id = {.origin = m_local, .sequence = operation.dependencies[m_local] + 1};
        ++operation.timestamp;

        // Refuse a record the journal cannot hold before executing anything.
        if (m_size == Capacity || !has_room(operation, now))
            return Result::Full;

        // The guard and the new operation need the complete view; a pending rebuild finishes here.
        fold(unbounded);

        if (m_app.admit && !m_app.admit(m_view, payload, execution_context(operation)))
            return Result::Invalid;

        const auto result = accept_operation(operation, now, false);
        if (result == Result::Applied && accepted)
            *accepted = operation.id;

        return result;
    }

    Result seal(std::uint32_t timestamp, TimePoint now) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        std::uint32_t sequence = m_base.retired_sequences[m_local];
        if (timestamp < m_base.retired_timestamps[m_local])
            return Result::Invalid;

        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& operation = m_records[i].operation;
            if (operation.id.origin != m_local)
                continue;

            if (operation.timestamp > timestamp)
                return Result::Invalid;

            sequence = std::max(sequence, operation.id.sequence);
        }

        if (const auto own = latest_seal(m_local); own && timestamp < own->timestamp)
            return Result::Invalid;

        return accept_seal({m_local, sequence, timestamp}, now, false);
    }

    Result receive(const OperationType& operation, TimePoint now) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        if (operation.id.origin == m_local && !retired(operation.id) && !find(operation.id, m_size))
            return Result::Invalid;

        // Held: not stored and not acknowledged, so its sender keeps it and sends it again once this replica takes it.
        if (m_holding && operation.id.origin != m_local && !retired(operation.id) && !find(operation.id, m_size))
            return Result::Waiting;

        return accept_operation(operation, now, false);
    }

    Result receive(Watermark seal, TimePoint now) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        if (seal.origin == m_local && !has_seal(seal) && seal.timestamp > m_base.seals[m_local].timestamp)
            return Result::Invalid;

        return accept_seal(seal, now, false);
    }

    Result receive(Commit commit, TimePoint now) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        if (m_local == m_epoch.authority && commit.position >= committed_count())
            return Result::NotAuthority;

        return accept_commit(commit, now, false);
    }

    /**
     * While `on`, another member's new operations are held: `receive` answers `Waiting` and neither stores nor
     * acknowledges them, and commits after them wait too. A device of a game whose remote reconciliation is
     * `duringPause` holds the root's operations while it plays (tet/docs/neighborhood-interactions.md#remote-reconciliation
     * ).
     */
    void hold_peers(bool on) {
        m_holding = on;
    }

    /** Acknowledge a duplicate whose exact content the caller verified in its archive. */
    Result accept_archived_duplicate(TimePoint now) {
        const auto status = admit(now);
        return status == Result::Applied ? Result::Duplicate : status;
    }

    /** Appends one authorized record. Call again to drain eligible work. */
    Result commit(TimePoint now, Commit* accepted = nullptr) {
        const auto status = admit(now);
        if (status != Result::Applied)
            return status;

        if (m_local != m_epoch.authority)
            return Result::NotAuthority;

        const CommitContext context{.now = now, .complete_watermark = complete_watermark()};
        auto sorted = ordered(m_size);
        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& record = m_records[sorted[i]];
            const auto& operation = record.operation;
            if (!record.ready || record.committed || !dependencies_committed(operation))
                continue;

            if (!m_policy.select(CommitCandidate{.id = operation.id,
                                                 .timestamp = operation.timestamp,
                                                 .first_received = record.first_received},
                                 context, m_policy.timeout))
                continue;

            Commit next{.position = committed_count(), .id = operation.id};
            if (m_discard) {
                const auto skip = m_discard(m_discard_context, operation, now);
                if (!skip)
                    return Result::Waiting;

                next.discarded = *skip && operation.stable.authorization == Authorization::None;
            }

            if (m_judge && !next.discarded)
                next.dropped = m_judge(m_judge_context, m_committed_state, operation,
                                       execution_context(operation, order_key(operation) < m_greatest_commit));

            const auto result = accept_commit(next, now, false);
            if (result == Result::Applied && accepted)
                *accepted = next;

            return result;
        }

        return Result::Waiting;
    }

    /** Stream a complete replay image in original admission order. */
    template <class Visitor> bool checkpoint_each(Visitor&& visit) const {
        if (!ready() || m_fault || m_writing)
            return false;

        for (std::size_t i = 0; i < m_admission_size; ++i) {
            const auto admitted = m_admission[i];
            switch (admitted.kind) {
            case Kind::Operation:
                if (!visit(RecordType{m_records[admitted.index].operation}, admitted.now))
                    return false;

                break;
            case Kind::Seal:
                if (!visit(RecordType{m_seals[admitted.index]}, admitted.now))
                    return false;

                break;
            case Kind::Commit: {
                const auto& entry = m_records[m_commits[admitted.index]];
                const Commit commit{.position = compacted_count() + admitted.index,
                                    .id = entry.operation.id,
                                    .discarded = entry.discarded,
                                    .dropped = entry.dropped};
                if (!visit(RecordType{commit}, admitted.now))
                    return false;

                break;
            }
            }
        }

        return true;
    }

    std::uint32_t compacted_count() const {
        return m_base.committed_count;
    }

    /// Operations committed, compacted ones included: the same on every replica that holds the same committed prefix.
    std::uint32_t committed_count() const {
        return compacted_count() + static_cast<std::uint32_t>(m_commit_size);
    }

    bool has_compaction() const {
        return m_base.publication_revision > 1;
    }

    const Compaction& compaction() const {
        return m_base;
    }

    /** Prepare an image while the caller owns the replica. The archive frontier
     * is the number of commit positions backed by durable authority history.
     */
    Result prepare_compaction(std::uint32_t archive_frontier, Compaction& out, CanForget can_forget = nullptr,
                              void* context = nullptr) const {
        if (m_fault)
            return Result::JournalFault;

        if (!ready() || m_writing)
            return Result::Invalid;

        if (archive_frontier < committed_count())
            return Result::Waiting;

        auto plan = m_base;
        plan.committed_count = committed_count();
        plan.committed_state = m_committed_state;
        plan.greatest_id = {.origin = m_greatest_commit.origin, .sequence = m_greatest_commit.sequence};
        plan.greatest_timestamp = m_greatest_commit.timestamp;
        plan.now = m_now;
        plan.source_revision = publication_revision();
        plan.publication_revision += static_cast<std::uint32_t>(2 * m_commit_size);
        for (std::size_t i = 0; i < m_commit_size; ++i) {
            const auto& item = m_records[m_commits[i]];
            const auto& op = item.operation;
            if ((!can_forget || !can_forget(context, op)) ||
                (op.stable.authorization != Authorization::None && !item.stable))
                return Result::Waiting;

            plan.retired_sequences[op.id.origin] = op.id.sequence;
            plan.retired_timestamps[op.id.origin] = op.timestamp;
            if (item.stable) {
                const auto& effect = op.stable;
                auto& value = plan.stable_values[effect.target];
                value = merge_contribution(effect.target, value.value_or(0), effect.value);
                auto& component = plan.stable_components[effect.target][op.id.origin];
                component = merge_contribution(effect.target, component, effect.value);
            }
        }

        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& item = m_records[i];
            const auto id = item.operation.stable.requires_id;
            if (!item.committed && valid_id(id) && !retired(id) && id.sequence <= plan.retired_sequences[id.origin])
                return Result::Waiting;
        }

        for (std::size_t i = 0; i < m_seal_size; ++i) {
            const auto seal = m_seals[i];
            if (seal.sequence > plan.retired_sequences[seal.origin])
                continue;

            auto& latest = plan.seals[seal.origin];
            if (seal.timestamp > latest.timestamp)
                latest = seal;

            ++plan.publication_revision;
        }

        if (plan.publication_revision == m_base.publication_revision)
            return Result::Waiting;

        out = plan;
        return Result::Applied;
    }

    /** Stream any retained records in their original admission order. */
    template <class Visitor> bool checkpoint_each_compacted(const Compaction& plan, Visitor&& visit) const {
        if (!current(plan))
            return false;

        for (std::size_t i = 0; i < m_admission_size; ++i) {
            const auto admitted = m_admission[i];
            if (retire_admission(plan, admitted))
                continue;

            if (admitted.kind == Kind::Operation) {
                if (!visit(RecordType{m_records[admitted.index].operation}, admitted.now))
                    return false;

            } else if (!visit(RecordType{m_seals[admitted.index]}, admitted.now))
                return false;
        }

        return true;
    }

    /** Install a prepared image after the durable checkpoint succeeds. */
    bool apply_compaction(const Compaction& plan) noexcept {
        if (!current(plan))
            return false;

        std::size_t admissions = 0;
        std::size_t operations = 0;
        std::size_t seals = 0;
        for (std::size_t i = 0; i < m_admission_size; ++i) {
            auto admitted = m_admission[i];
            if (retire_admission(plan, admitted))
                continue;

            if (admitted.kind == Kind::Operation) {
                m_records[operations] = m_records[admitted.index];
                admitted.index = static_cast<Index>(operations++);
            } else {
                m_seals[seals] = m_seals[admitted.index];
                admitted.index = static_cast<Index>(seals++);
            }

            m_admission[admissions++] = admitted;
        }

        m_base = plan;
        m_size = operations;
        m_seal_size = seals;
        m_commit_size = 0;
        m_admission_size = admissions;
        return true;
    }

    bool restore_compaction(const Compaction& plan) {
        if (!pristine() || !ready() || !valid_compaction(plan))
            return false;

        for (std::size_t target = 0; target < Targets; ++target) {
            auto& ledger = m_ledger[target];
            const auto value = plan.stable_values[target];
            switch (m_targets[target]) {
            case Lattice::Flag:
                if (*value == 1)
                    ledger.flag.raise();

                break;
            case Lattice::Maximum:
                if (value)
                    ledger.maximum.advance_to(*value);

                ledger.present = value.has_value();
                break;
            case Lattice::Counter:
                ledger.counter = *value;
                break;
            }
        }

        m_base = plan;
        m_committed_state = plan.committed_state;
        m_view = plan.committed_state;
        m_rebuild.reset();
        m_greatest_commit = {.timestamp = plan.greatest_timestamp,
                             .origin = plan.greatest_id.origin,
                             .sequence = plan.greatest_id.sequence};
        return true;
    }

    void finish_compaction_restore() {
        m_now = std::max(m_now, m_base.now);
    }

    /** Replay records from the local trusted journal, before live ingress. */
    Result restore(const RecordType& record, TimePoint now) {
        if (m_live || !ready() || now < m_now || m_writing)
            return Result::Invalid;

        return std::visit(
            [&](const auto& event) {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (std::is_same_v<Event, OperationType>)
                    return accept_operation(event, now, true);

                else if constexpr (std::is_same_v<Event, Watermark>)
                    return accept_seal(event, now, true);
                else
                    return accept_commit(event, now, true);
            },
            record);
    }

  private:
    static constexpr std::uint32_t max_word = std::numeric_limits<std::uint32_t>::max();
    using Index = std::uint16_t;
    enum class Kind : std::uint8_t { Operation, Seal, Commit };
    struct Admission {
        TimePoint now = 0;
        Index index = 0;
        Kind kind = Kind::Operation;
    };
    struct Entry {
        OperationType operation{};
        TimePoint first_received = 0;
        // Bit fields keep a window slot at its former size; there are 128 of them.
        bool ready : 1 = false;
        bool committed : 1 = false;
        bool discarded : 1 = false; ///< Committed as skipped: never executed in the committed history.
        bool dropped : 1 = false;   ///< Committed with its tentative part failed: final part and merge only.
        bool stable : 1 = false;
        // Resolve immutable archive evidence before persistence so ledger growth uses RAM only.
        bool archived_stable_proof : 1 = false;
    };
    struct Ledger {
        lvar::Flag flag{};
        bool present = false;
        lvar::Maximum maximum{0, max_word};
        std::uint32_t counter = 0;
        std::uint32_t increment_limit = max_word / Capacity;
    };

    Epoch<Members> m_epoch;
    Origin m_local;
    App m_app;
    std::array<Lattice, Targets> m_targets;
    CommitPolicy m_policy;
    Persist m_persist;
    void* m_journal;
    ArchiveLookup m_archive_lookup = nullptr;
    void* m_archive_context = nullptr;
    Discard m_discard = nullptr;
    void* m_discard_context = nullptr;
    Judge m_judge = nullptr;
    void* m_judge_context = nullptr;
    std::array<Entry, Capacity> m_records{};
    std::array<Index, Capacity> m_commits{};
    std::array<Watermark, SealCapacity> m_seals{};
    std::array<Ledger, Targets> m_ledger{};
    std::array<Admission, Capacity * 2 + SealCapacity> m_admission{};
    std::size_t m_admission_size = 0;
    std::size_t m_size = 0;
    std::size_t m_commit_size = 0;
    std::size_t m_seal_size = 0;
    TimePoint m_now = 0;
    State m_committed_state;
    struct OrderKey {
        std::uint32_t timestamp;
        Origin origin;
        std::uint32_t sequence;
        auto operator<=>(const OrderKey&) const = default;
    };
    /// A view being rebuilt from the committed state, one operation at a time in tentative order.
    struct Rebuild {
        State state;
        std::optional<OrderKey> last; ///< The last operation folded into `state`; empty before the first.
    };
    // The view is a cache of the committed state plus the tentative operations: view() completes it on demand.
    mutable State m_view;
    mutable std::optional<Rebuild> m_rebuild;
    mutable std::uint64_t m_executions = 0;
    Room m_room = nullptr;
    Compaction m_base{};
    OrderKey m_greatest_commit{};
    bool m_valid = false;
    bool m_initialized = false;
    bool m_live = false;
    bool m_writing = false;
    bool m_fault = false;
    bool m_holding = false; ///< Another member's new operations wait; see `hold_peers`.

    bool retire_admission(const Compaction& plan, Admission admitted) const noexcept {
        switch (admitted.kind) {
        case Kind::Operation:
            return m_records[admitted.index].committed;
        case Kind::Seal: {
            const auto seal = m_seals[admitted.index];
            return seal.sequence <= plan.retired_sequences[seal.origin];
        }

        case Kind::Commit:
            return true;
        }

        return false;
    }

    bool current(const Compaction& plan) const noexcept {
        if (!ready() || m_fault || m_writing || plan.now != m_now || plan.committed_count != committed_count() ||
            plan.source_revision != publication_revision() || plan.publication_revision <= m_base.publication_revision)
            return false;

        auto revision = publication_revision();
        for (std::size_t i = 0; i < m_admission_size; ++i)
            if (!retire_admission(plan, m_admission[i]))
                --revision;

        return revision == plan.publication_revision;
    }

    bool valid_compaction(const Compaction& plan) const {
        if (plan.publication_revision <= 1)
            return false;

        const auto operation_revision = 1 + 2 * static_cast<std::uint64_t>(plan.committed_count);
        auto minimum_revision = operation_revision;
        auto maximum_revision = operation_revision;
        std::uint64_t total = 0;
        OrderKey greatest{};
        for (std::size_t member = 0; member < Members; ++member) {
            const auto sequence = plan.retired_sequences[member];
            const auto timestamp = plan.retired_timestamps[member];
            if ((sequence == 0) != (timestamp == 0) || sequence > timestamp)
                return false;

            total += sequence;
            if (sequence != 0)
                greatest = std::max(
                    greatest,
                    OrderKey{.timestamp = timestamp, .origin = static_cast<Origin>(member), .sequence = sequence});

            const auto seal = plan.seals[member];
            if (seal.timestamp == 0) {
                if (seal != Watermark{})
                    return false;

            } else {
                if (seal.origin != member || seal.sequence > sequence || seal.timestamp < seal.sequence ||
                    !agrees(seal, sequence, timestamp))
                    return false;

                ++minimum_revision;
                maximum_revision += seal.timestamp;
            }
        }

        if (total != plan.committed_count || plan.publication_revision < minimum_revision ||
            plan.publication_revision > maximum_revision ||
            greatest != OrderKey{.timestamp = plan.greatest_timestamp,
                                 .origin = plan.greatest_id.origin,
                                 .sequence = plan.greatest_id.sequence})
            return false;

        // Each retired operation contributes to at most one target.
        std::array<std::uint64_t, Members> minimum_contributions{};
        std::uint64_t zero_maxima = 0;
        for (std::size_t target = 0; target < Targets; ++target) {
            const auto value = plan.stable_values[target];
            if (m_targets[target] == Lattice::Flag && (!value || *value > 1))
                return false;

            if (m_targets[target] == Lattice::Counter && !value)
                return false;

            const auto baseline = m_base.stable_values[target];
            if (baseline && (!value || *value < *baseline))
                return false;

            if (m_targets[target] == Lattice::Maximum && value == 0 && !baseline)
                ++zero_maxima;

            std::uint64_t merged = baseline.value_or(0);
            for (std::size_t writer = 0; writer < Members; ++writer) {
                const auto component = plan.stable_components[target][writer];
                if (component != 0 && plan.retired_sequences[writer] == 0)
                    return false;

                if (m_targets[target] == Lattice::Counter) {
                    if (component != 0) {
                        const auto limit = m_ledger[target].increment_limit;
                        if (limit == 0)
                            return false;

                        minimum_contributions[writer] += 1 + (component - 1) / limit;
                    }

                    merged += component;
                } else {
                    minimum_contributions[writer] += component != 0;
                    merged = std::max(merged, static_cast<std::uint64_t>(component));
                }
            }

            if (merged != value.value_or(0))
                return false;
        }

        auto minimum_total = zero_maxima;
        for (std::size_t writer = 0; writer < Members; ++writer) {
            if (minimum_contributions[writer] > plan.retired_sequences[writer])
                return false;

            minimum_total += minimum_contributions[writer];
        }

        return minimum_total <= total;
    }

    std::uint32_t merge_contribution(Target target, std::uint32_t total, std::uint32_t contribution) const {
        return m_targets[target] == Lattice::Counter ? total + contribution : std::max(total, contribution);
    }

    bool has_initial_state() const {
        return !m_app.requires_initialization || m_initialized;
    }

    void require_initial_state() const {
        if (!has_initial_state())
            throw std::logic_error("Bayou replica requires a setup baseline");
    }

    Result admit(TimePoint now) {
        if (m_fault)
            return Result::JournalFault;

        if (!ready() || m_writing || now < m_now)
            return Result::Invalid;

        m_live = true;
        return Result::Applied;
    }

    bool retired(OperationId id) const {
        return valid_id(id) && id.sequence <= m_base.retired_sequences[id.origin];
    }

    bool lookup_retired(OperationId id, OperationType& operation) const {
        return retired(id) && m_archive_lookup && m_archive_lookup(m_archive_context, id, operation) &&
               operation.id == id;
    }

    static OrderKey order_key(const OperationType& op) {
        return {.timestamp = op.timestamp, .origin = op.id.origin, .sequence = op.id.sequence};
    }

    bool valid_id(OperationId id) const {
        return id.origin < Members && id.sequence != 0;
    }

    std::optional<Index> find(OperationId id, std::size_t size) const {
        for (std::size_t i = 0; i < size; ++i)
            if (m_records[i].operation.id == id)
                return static_cast<Index>(i);

        return std::nullopt;
    }

    bool has_seal(Watermark seal) const {
        return (seal.origin < Members && m_base.seals[seal.origin].timestamp && m_base.seals[seal.origin] == seal) ||
               std::find(m_seals.begin(), m_seals.begin() + m_seal_size, seal) != m_seals.begin() + m_seal_size;
    }

    static bool before(const OperationType& a, const OperationType& b) {
        return order_key(a) < order_key(b);
    }

    std::array<Index, Capacity> ordered(std::size_t size) const {
        std::array<Index, Capacity> order{};
        for (std::size_t i = 0; i < size; ++i)
            order[i] = static_cast<Index>(i);

        std::sort(order.begin(), order.begin() + size,
                  [&](Index a, Index b) { return before(m_records[a].operation, m_records[b].operation); });
        return order;
    }

    bool valid_stable(const OperationType& operation) const {
        const auto& effect = operation.stable;
        if (m_app.resolve_stable) {
            const auto expected = m_app.resolve_stable(operation.payload);
            if (!expected || effect != *expected)
                return false;
        }

        if (effect.authorization == Authorization::None)
            return effect == StableContribution{};

        if (effect.target >= Targets)
            return false;

        const auto kind = m_targets[effect.target];
        if (kind == Lattice::Flag && effect.value != 1)
            return false;

        // Every possible admitted set and its initial value must fit u32,
        // regardless of delivery order.
        if (kind == Lattice::Counter && (effect.value == 0 || effect.value > m_ledger[effect.target].increment_limit))
            return false;

        const bool threshold = effect.threshold != no_target;
        const bool requires_id = effect.requires_id.sequence != 0;
        if (!requires_id && effect.requires_id.origin != 0)
            return false;

        if (!threshold && effect.threshold_value != 0)
            return false;

        if (effect.authorization == Authorization::Unconditional)
            return !threshold && !requires_id;

        if (effect.authorization != Authorization::Stable || (!threshold && !requires_id))
            return false;

        if (requires_id && (!valid_id(effect.requires_id) ||
                            operation.dependencies[effect.requires_id.origin] < effect.requires_id.sequence))
            return false;

        if (!threshold)
            return true;

        if (effect.threshold >= Targets)
            return false;

        const auto threshold_kind = m_targets[effect.threshold];
        return threshold_kind != Lattice::Flag || effect.threshold_value == 1;
    }

    static bool has_timestamp_gap(std::uint32_t earlier, std::uint32_t later, std::uint32_t distance) {
        return later >= earlier && later - earlier >= distance;
    }

    static bool agrees(Watermark seal, std::uint32_t sequence, std::uint32_t timestamp) {
        if (sequence <= seal.sequence)
            return has_timestamp_gap(timestamp, seal.timestamp, seal.sequence - sequence);

        return has_timestamp_gap(seal.timestamp, timestamp, sequence - seal.sequence);
    }

    static bool agrees(Watermark seal, const OperationType& operation) {
        return seal.origin != operation.id.origin || agrees(seal, operation.id.sequence, operation.timestamp);
    }

    static bool compatible_seals(Watermark earlier, Watermark later) {
        if (earlier.timestamp > later.timestamp)
            std::swap(earlier, later);

        return earlier.timestamp != later.timestamp && earlier.sequence <= later.sequence &&
               has_timestamp_gap(earlier.timestamp, later.timestamp, later.sequence - earlier.sequence);
    }

    static bool can_depend_on(const OperationType& operation, Origin origin, std::uint32_t sequence,
                              std::uint32_t timestamp) {
        // A missing range still needs one timestamp per origin sequence.
        const auto dependency = operation.dependencies[origin];
        return dependency < sequence ||
               (operation.timestamp > timestamp && operation.timestamp - timestamp > dependency - sequence);
    }

    static bool compatible(Watermark seal, const OperationType& operation) {
        return agrees(seal, operation) && (operation.dependencies[seal.origin] <= seal.sequence ||
                                           can_depend_on(operation, seal.origin, seal.sequence, seal.timestamp));
    }

    std::optional<std::uint32_t> complete_watermark() const {
        std::uint32_t result = max_word;
        for (std::size_t member = 0; member < Members; ++member) {
            std::uint32_t latest = m_base.seals[member].timestamp;
            for (std::size_t i = 0; i < m_seal_size; ++i) {
                const auto& seal = m_seals[i];
                if (seal.origin != member || seal.timestamp <= latest)
                    continue;

                const auto index = find(OperationId{.origin = seal.origin, .sequence = seal.sequence}, m_size);
                if (seal.sequence <= m_base.retired_sequences[member] || (index && m_records[*index].ready))
                    latest = seal.timestamp;
            }

            if (latest == 0)
                return std::nullopt;

            result = std::min(result, latest);
        }

        return result;
    }

    bool dependencies_committed(const OperationType& operation) const {
        for (std::size_t origin = 0; origin < Members; ++origin) {
            const auto seq = operation.dependencies[origin];
            if (seq <= m_base.retired_sequences[origin])
                continue;

            const auto index = find(OperationId{.origin = static_cast<Origin>(origin), .sequence = seq}, m_size);
            if (!index || !m_records[*index].committed)
                return false;
        }

        return true;
    }

    ExecutionContext execution_context(const OperationType& operation, bool late = false) const {
        return {.id = operation.id,
                .timestamp = operation.timestamp,
                .late = late,
                .reason = late ? Reason::Late : Reason::None,
                .epoch = m_epoch.epoch,
                .origin_identity = m_epoch.members[operation.id.origin],
                .owner_identity = m_app.owner_scoped ? m_epoch.members.back() : 0};
    }

    /// Execute one operation in place. Late against `greatest`, the greatest committed operation; `commit` gives the
    /// authority's verdict on a committed one.
    void execute(State& state, const OperationType& operation, OrderKey greatest, const Commit* commit = nullptr) const {
        ++m_executions;
        const bool late = order_key(operation) < greatest;
        auto context = execution_context(operation, late);
        context.dropped = commit && commit->dropped;
        context.discarded = commit && commit->discarded;
        const bool passes = !m_app.check || m_app.check(state, operation.payload, context);
        if (m_app.reconcile && (late || !passes)) {
            if (!late)
                context.reason = Reason::DependencyCheck;

            m_app.reconcile(state, operation.payload, context);
        } else if (passes) {
            m_app.apply(state, operation.payload, context);
        }
    }

    static constexpr std::size_t unbounded = std::numeric_limits<std::size_t>::max();

    /// The view's operations: ready and not committed.
    bool tentative(std::size_t index) const {
        return m_records[index].ready && !m_records[index].committed;
    }

    /// The first tentative operation in order after `after`, or after none.
    std::optional<Index> next_tentative(std::optional<OrderKey> after) const {
        std::optional<Index> next;
        for (std::size_t i = 0; i < m_size; ++i) {
            if (!tentative(i))
                continue;

            const auto key = order_key(m_records[i].operation);
            if ((!after || *after < key) && (!next || key < order_key(m_records[*next].operation)))
                next = static_cast<Index>(i);
        }

        return next;
    }

    /// Start the view again from the committed state; the next fold executes every tentative operation.
    void restart_view() {
        m_rebuild = Rebuild{.state = m_committed_state, .last = std::nullopt};
    }

    /**
     * Continue a pending rebuild, executing at most `budget` operations; the view is complete once no tentative
     * operation is left after the last one folded. An exception leaves the rebuild where it was.
     */
    bool fold(std::size_t budget) const {
        if (!m_rebuild)
            return true;

        for (;;) {
            const auto next = next_tentative(m_rebuild->last);
            if (!next) {
                m_view = m_rebuild->state;
                m_rebuild.reset();
                return true;
            }

            if (budget == 0)
                return false;

            const auto& operation = m_records[*next].operation;
            execute(m_rebuild->state, operation, m_greatest_commit);
            m_rebuild->last = order_key(operation);
            --budget;
        }
    }

    bool has_room(const OperationType& operation, TimePoint now) const {
        return !m_room || !m_persist || m_room(m_journal, RecordType{operation}, now);
    }

    void grow_ledger() {
        bool changed;
        do {
            changed = false;
            for (std::size_t i = 0; i < m_size; ++i) {
                auto& item = m_records[i];
                const auto& effect = item.operation.stable;
                if (!item.ready || item.stable || effect.authorization == Authorization::None)
                    continue;

                if (effect.requires_id.sequence != 0 && !item.archived_stable_proof) {
                    const auto proof = find(effect.requires_id, m_size);
                    if (!proof || !m_records[*proof].stable)
                        continue;
                }

                if (effect.threshold != no_target) {
                    const auto threshold = stable_value(effect.threshold);
                    if (!threshold || *threshold < effect.threshold_value)
                        continue;
                }

                auto& value = m_ledger[effect.target];
                switch (m_targets[effect.target]) {
                case Lattice::Flag:
                    value.flag.raise();
                    break;
                case Lattice::Maximum:
                    value.maximum.advance_to(effect.value);
                    value.present = true;
                    break;
                case Lattice::Counter:
                    value.counter += effect.value;
                    break;
                }

                item.stable = true;
                changed = true;
            }
        } while (changed);
    }

    Result persist(const RecordType& record, TimePoint now, bool recovering) {
        if (!m_persist || recovering)
            return Result::Applied;

        m_writing = true;
        WriteResult result;
        try {
            result = m_persist(m_journal, record, now);
        } catch (...) {
            result = WriteResult::Fault;
        }

        m_writing = false;
        if (result == WriteResult::Accepted)
            return Result::Applied;

        if (result == WriteResult::Full)
            return Result::Full;

        if (result == WriteResult::Waiting)
            return Result::Waiting;

        m_fault = true;
        return Result::JournalFault;
    }

    Result accept_operation(const OperationType& operation, TimePoint now, bool recovering) {
        const auto id = operation.id;
        if (!valid_id(id) || operation.timestamp == 0 || operation.dependencies[id.origin] != id.sequence - 1 ||
            !valid_stable(operation))
            return Result::Invalid;

        for (const auto dependency : operation.dependencies)
            if (operation.timestamp <= dependency)
                return Result::Invalid;

        if (retired(id))
            return Result::Obsolete;

        if (const auto existing = find(id, m_size))
            return m_records[*existing].operation == operation ? Result::Duplicate : Result::Invalid;

        for (Origin origin = 0; origin < Members; ++origin)
            if (!can_depend_on(operation, origin, m_base.retired_sequences[origin], m_base.retired_timestamps[origin]))
                return Result::Invalid;

        for (std::size_t i = 0; i < m_size; ++i) {
            const auto& known = m_records[i].operation;
            if (!can_depend_on(operation, known.id.origin, known.id.sequence, known.timestamp) ||
                !can_depend_on(known, id.origin, id.sequence, operation.timestamp))
                return Result::Invalid;
        }

        if (!recovering) {
            for (std::size_t origin = 0; origin < Members; ++origin) {
                const auto seq = operation.dependencies[origin];
                if (seq == 0 || seq > m_base.retired_sequences[origin] ||
                    operation.timestamp > m_base.retired_timestamps[origin])
                    continue;

                if (seq == m_base.retired_sequences[origin])
                    return Result::Invalid;

                OperationType archived;
                if (!lookup_retired({static_cast<Origin>(origin), seq}, archived))
                    return Result::Waiting;

                if (operation.timestamp <= archived.timestamp)
                    return Result::Invalid;
            }
        }

        bool archived_stable_proof = false;
        if (retired(operation.stable.requires_id)) {
            const auto proof = stable_proof(operation.stable.requires_id);
            if (proof == StableProof::Unknown)
                return Result::Waiting;

            archived_stable_proof = proof == StableProof::Established;
        }

        if (operation.stable.authorization != Authorization::None &&
            m_targets[operation.stable.target] == Lattice::Counter) {
            const auto target = operation.stable.target;
            std::uint64_t reserved = m_ledger[target].counter;
            for (std::size_t i = 0; i < m_size; ++i) {
                const auto& item = m_records[i];
                if (!item.stable && item.operation.stable.target == target)
                    reserved += item.operation.stable.value;
            }

            if (reserved + operation.stable.value > max_word)
                return Result::Full;
        }

        for (const auto seal : m_base.seals)
            if (seal.timestamp && !compatible(seal, operation))
                return Result::Invalid;

        for (std::size_t i = 0; i < m_seal_size; ++i)
            if (!compatible(m_seals[i], operation))
                return Result::Invalid;

        if (m_size == Capacity || publication_revision() == max_word)
            return Result::Full;

        m_records[m_size] = {
            .operation = operation, .first_received = now, .archived_stable_proof = archived_stable_proof};
        const auto size = m_size + 1;
        const auto order = ordered(size);
        std::array<bool, Capacity> ready{};
        for (std::size_t i = 0; i < size; ++i) {
            const auto index = order[i];
            const auto& staged = m_records[index].operation;
            ready[index] = true;
            for (std::size_t origin = 0; origin < Members; ++origin) {
                if (staged.dependencies[origin] <= m_base.retired_sequences[origin])
                    continue;

                const auto dep = find(
                    OperationId{.origin = static_cast<Origin>(origin), .sequence = staged.dependencies[origin]}, size);
                if (dep && m_records[*dep].operation.timestamp >= staged.timestamp)
                    return Result::Invalid;

                if (!dep || !ready[*dep])
                    ready[index] = false;
            }
        }

        if (!recovering && !has_room(operation, now))
            return Result::Full;

        // Operations this one makes ready, the operation itself included, join the view. When they all come after
        // every operation already in it, as an owner's own new operation does, executing them on the view gives
        // exactly what replaying the whole window would; otherwise the view is rebuilt.
        std::optional<OrderKey> view_last;
        std::optional<OrderKey> joining_first;
        for (std::size_t i = 0; i < size; ++i) {
            const auto key = order_key(m_records[i].operation);
            if (i < m_size && tentative(i))
                view_last = std::max(view_last.value_or(key), key);
            else if (ready[i] && !m_records[i].committed)
                joining_first = std::min(joining_first.value_or(key), key);
        }

        const bool in_order = joining_first && (!view_last || *view_last < *joining_first);
        std::optional<State> view;
        if (in_order && !m_rebuild) {
            view = m_view;
            for (std::size_t i = 0; i < size; ++i) {
                const auto index = order[i];
                const bool joins =
                    ready[index] && !m_records[index].committed && (index == m_size || !tentative(index));
                if (joins)
                    execute(*view, m_records[index].operation, m_greatest_commit);
            }
        }

        const auto outcome = persist(operation, now, recovering);
        if (outcome != Result::Applied)
            return outcome;

        m_admission[m_admission_size++] = {.now = now, .index = static_cast<Index>(m_size), .kind = Kind::Operation};
        m_size = size;
        for (std::size_t i = 0; i < size; ++i)
            m_records[i].ready = ready[i];

        if (view)
            m_view = *view;
        else if (joining_first && !m_rebuild)
            restart_view();
        else if (joining_first && m_rebuild->last && *joining_first < *m_rebuild->last)
            restart_view();

        grow_ledger();
        m_now = now;
        return Result::Applied;
    }

    Result accept_seal(Watermark seal, TimePoint now, bool recovering) {
        if (seal.origin >= Members || seal.timestamp == 0 || seal.timestamp < seal.sequence)
            return Result::Invalid;

        if (has_seal(seal))
            return Result::Duplicate;

        const auto covered = m_base.seals[seal.origin];
        if (covered.timestamp) {
            if (!compatible_seals(covered, seal))
                return Result::Invalid;

            if (seal.timestamp < covered.timestamp)
                return Result::Obsolete;
        }

        const auto sequence = m_base.retired_sequences[seal.origin];
        if (sequence) {
            const auto timestamp = m_base.retired_timestamps[seal.origin];
            if (!agrees(seal, sequence, timestamp))
                return Result::Invalid;

            if (seal.sequence < sequence) {
                OperationType archived;
                if (seal.sequence != 0) {
                    if (!lookup_retired({seal.origin, seal.sequence}, archived))
                        return Result::Waiting;

                    if (!agrees(seal, archived))
                        return Result::Invalid;
                }

                if (!lookup_retired({seal.origin, seal.sequence + 1}, archived))
                    return Result::Waiting;

                if (!agrees(seal, archived))
                    return Result::Invalid;
            }
        }

        for (std::size_t i = 0; i < m_seal_size; ++i) {
            const auto previous = m_seals[i];
            if (previous.origin != seal.origin)
                continue;

            if (!compatible_seals(previous, seal))
                return Result::Invalid;
        }

        for (std::size_t i = 0; i < m_size; ++i)
            if (!compatible(seal, m_records[i].operation))
                return Result::Invalid;

        if (m_seal_size == SealCapacity || publication_revision() == max_word)
            return Result::Full;

        const auto outcome = persist(seal, now, recovering);
        if (outcome != Result::Applied)
            return outcome;

        m_admission[m_admission_size++] = {.now = now, .index = static_cast<Index>(m_seal_size), .kind = Kind::Seal};
        m_seals[m_seal_size++] = seal;
        m_now = now;
        return Result::Applied;
    }

    Result accept_commit(Commit commit, TimePoint now, bool recovering) {
        if (!valid_id(commit.id) || commit.position == max_word)
            return Result::Invalid;

        if (commit.position < compacted_count())
            return Result::Obsolete;

        if (commit.position < committed_count())
            return committed(commit.position) == commit ? Result::Duplicate : Result::Invalid;

        if (retired(commit.id))
            return Result::Invalid;

        if (commit.position > committed_count())
            return Result::Waiting;

        if (publication_revision() == max_word)
            return Result::Full;

        const auto index = find(commit.id, m_size);
        if (!index || !m_records[*index].ready)
            return Result::Waiting;

        const auto& entry = m_records[*index];
        if (entry.committed || !dependencies_committed(entry.operation))
            return Result::Invalid;

        // A stable effect is irreversible once made, so an operation that carries one is never skipped.
        if (commit.discarded && entry.operation.stable.authorization != Authorization::None)
            return Result::Invalid;

        // A skipped operation leaves the committed state as it was. It still takes its place in the committed order,
        // so the late-ordering frontier is that of every committed operation, as compaction records it.
        //
        // When the operation is the first in the view's order and executes, the view already holds its effect, executed
        // against the same state with the same lateness, and every operation after it stays late exactly when it was:
        // the view stands, and the committed state needs one execution, or none when the view holds nothing else. Any
        // other commit rebuilds the view; see tet/docs/replication.md#cost-of-admission-and-commitment.
        const auto key = order_key(entry.operation);
        const auto greatest = std::max(m_greatest_commit, key);
        const bool first = next_tentative(std::nullopt) == index;
        const bool only = first && !next_tentative(key);
        const bool view_stands = first && !commit.discarded && !commit.dropped;
        const bool executes = !commit.discarded || m_app.keeps_final;

        std::optional<State> state;
        if (executes) {
            if (view_stands && only && !m_rebuild) {
                state = m_view;
            } else {
                state = m_committed_state;
                execute(*state, entry.operation, m_greatest_commit, &commit);
            }
        }

        const auto outcome = persist(commit, now, recovering);
        if (outcome != Result::Applied)
            return outcome;

        m_admission[m_admission_size++] = {
            .now = now, .index = static_cast<Index>(m_commit_size), .kind = Kind::Commit};
        m_records[*index].committed = true;
        m_records[*index].discarded = commit.discarded;
        m_records[*index].dropped = commit.dropped;
        m_commits[m_commit_size++] = *index;
        m_greatest_commit = greatest;
        if (state)
            m_committed_state = *state;

        // A pending rebuild that already folded this operation continues. One that has not holds only operations
        // committed since it started, so it holds the previous committed state, and starts again from this one.
        if (!view_stands)
            restart_view();
        else if (m_rebuild && (!m_rebuild->last || *m_rebuild->last < key))
            restart_view();

        m_now = now;
        return Result::Applied;
    }
};

} // namespace bricks::tet::bayou
