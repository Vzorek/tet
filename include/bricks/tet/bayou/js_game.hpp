#pragma once

#include "bricks/tet/bayou/card_report.hpp"
#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/setup.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/package.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet::bayou {

/**
 * @brief Time as one device sees it while it handles hardware input or renders. Never replicated.
 *
 * Rules never read it: a timed event records the game time once, and replay reads that record.
 */
struct DeviceTime {
    std::uint64_t now = 0;  ///< The device's local clock in ms, a hardware value.
    std::uint32_t game = 0; ///< Game time: how long the run has been running, by this device's timeline.
};

/// Who may see a field, as declared (`local`, `neighborhood`, `global`, `environment`). See tet/docs/scoped-setup.md.
enum class FieldScope : std::uint8_t { Local = 1, Neighborhood = 2, Global = 3, Environment = 4 };

/// A field's numeric code (owner class × 65536 + field code), its declared scope and its declared range.
struct FieldDescription {
    std::uint32_t code = 0;
    FieldScope scope = FieldScope::Local;
    std::uint32_t min = 0;
    std::uint32_t max = 0xffffffffu;
};

/// A partial-root runtime LVar: its field, how it joins, its slots (a KeyedCounter's key values from `first`) and a
/// Max's declared maximum.
struct LvarDescription {
    FieldDescription field{};
    LvarKind kind = LvarKind::Counter;
    std::uint32_t first = 0;
    std::uint32_t slots = 1;
    std::uint32_t max = 0xffffffffu;
};

/// One word of a class's own LVar component: its target's field code and kind, and the slot (a key value, else 0).
struct ComponentDescription {
    std::uint32_t code = 0;
    LvarKind kind = LvarKind::Counter;
    std::uint32_t slot = 0;
};

/// A test that a neighbor binding's `where` makes of one advertised value: field `code` is within `min` through `max`.
struct NeighborCondition {
    std::uint32_t code = 0;
    std::uint32_t min = 0;
    std::uint32_t max = 0xffffffffu;
};

/**
 * @brief What a neighbor binding asks for: a neighbor of class `class_index` at most `range` away (0 touch, 1 near, 2
 * far, as `partial::Distance`) whose advertised values pass every test of `where`.
 *
 * `binding` tells the class's bindings apart, so that a device can keep the neighbor a binding bound last while it is
 * among the nearest. See tet/docs/neighborhood-interactions.md#neighbor-bindings.
 */
struct NeighborQuery {
    std::uint32_t binding = 0;
    std::uint32_t class_index = 0;
    std::uint8_t range = 2;
    std::span<const NeighborCondition> where{};
};

/**
 * @brief Values a partial-root runtime rule reads from outside its class's state.
 *
 * Codes are field codes (owner class × 65536 + field code); `slot` is a KeyedCounter's key value, else 0. What to
 * answer is the caller's: a device creating an event answers from what it has heard; one replaying a journaled event
 * answers LVar thresholds with the largest value, since a threshold that held stays true; a root replays the values
 * its record holds. See tet/docs/partial-root-games.md.
 */
class Reads {
  public:
    virtual ~Reads() = default;

    /// The joined value of LVar `code` at `slot`.
    virtual std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const = 0;

    /// The max or sum of neighborhood field `code` over the owners in reach, other than this device.
    virtual std::uint32_t neighborhood(Observation aggregate, std::uint32_t code) const = 0;

    /// The neighbor `query` binds: its 6-byte id, or 0 if none matches.
    virtual DeviceId neighbor(const NeighborQuery&) const {
        return 0;
    }

    /// The value of field `code` that neighbor `owner` advertised last, or `absent` if it advertised none.
    virtual std::uint32_t neighbor_value(DeviceId, std::uint32_t, std::uint32_t absent) const {
        return absent;
    }

    /// The game time at which this device last heard neighbor `owner`, if it knows.
    virtual std::optional<std::uint32_t> heard(DeviceId) const {
        return std::nullopt;
    }

    /// The game time at which this device last heard the neighbor heard longest ago among those an aggregate of
    /// neighborhood field `code` covers, or nothing if none is in reach.
    virtual std::optional<std::uint32_t> heard(Observation, std::uint32_t) const {
        return std::nullopt;
    }

    /**
     * Global field `code` of a singleton class: on a device, its latest value heard published, or nothing if none
     * was; on the full root judging a commit, its owner's committed value.
     */
    virtual std::optional<std::uint32_t> global(std::uint32_t) const {
        return std::nullopt;
    }

    /**
     * Physical field `index` as the device's poll function reports it, clamped to its range (`JsGame::poll`).
     * @throws std::runtime_error Where nothing is polled: replay, the root, a class without a poll function.
     */
    virtual std::uint32_t physical(std::uint32_t) const {
        throw std::runtime_error("no physical state here");
    }
};

/**
 * @brief Receives what a partial-root runtime rule emits while it runs.
 *
 * Calls arrive during `JsGame::execute`. Unless that returns `Applied`, the receiver drops the requests and
 * timeline events it got from that call. LVar reads are reported whatever the outcome, since a root records them with
 * every request it consumes, a false guard included.
 */
class Effects {
  public:
    virtual ~Effects() = default;

    /// A device's request of `type` to the root, its data in capture-name order.
    virtual void request(std::uint32_t type, std::span<const std::uint32_t> data) = 0;

    /// The root's timeline event of `type`, its data in capture-name order.
    virtual void push_timeline_event(std::uint32_t type, std::span<const std::uint32_t> data) = 0;

    /// A read of LVar `code` at `slot` that the rule made through `Reads`.
    virtual void read(std::uint32_t code, std::uint32_t slot, std::uint32_t value) = 0;

    /// A device's event starts transaction `type` with neighbor `owner` (0 when none is bound), sending `data`; the
    /// event recorded `game_time`.
    virtual void start(std::uint32_t, DeviceId, std::span<const std::uint32_t>, std::uint32_t) {}
};

/**
 * @brief A timeline event that a device class of a game with a full root has no reaction to, as an operation of the
 * device's own history.
 *
 * A device turns every timeline event it applies into an operation, so its history holds the largest timeline event
 * number applied (`JsGame::timeline_events`). Payload: word 0 is `marker | type`, word 1 the timeline event number, the
 * rest zero. Event codes never set b30, and card reports set b31. See
 * tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root.
 */
struct TimelineEventMark {
    static constexpr std::uint32_t marker = 0x4000'0000;

    static bool marks(std::uint32_t first_word) {
        return (first_word & 0xc000'0000) == marker;
    }
};

/**
 * @brief A merged run of tick firings of a device class of a game with a full root, as one operation of the device's
 * own history (tet/docs/neighborhood-interactions.md#tick-merging).
 *
 * Payload: word 0 is `marker | count`, the periods merged (at least 2); word 1 the period in ms; word 2 the session
 * clock at its first period in a game that records creation, else 0; then one period's firings in order, each its
 * tick's code and recorded words, the same every period. The rest is zero. Every replica applies each firing as the
 * operation it stands for, in order. Event codes never set b29, timeline event marks set b30 and card reports b31.
 */
struct RunMark {
    static constexpr std::uint32_t marker = 0x2000'0000;
    static constexpr std::size_t header = 3;

    static bool marks(std::uint32_t first_word) {
        return (first_word & 0xe000'0000) == marker;
    }
};

/**
 * Runtime-loaded game logic, with an optional device adapter. Template arguments
 * are firmware capacity limits, never game schemas. Only compiler-generated
 * deterministic handlers may be installed; this is not a verifier for arbitrary
 * JavaScript callbacks. Logic and device adapter register in two sealed phases; see
 * tet/docs/bayou-runtime.md#native-execution-boundary.
 *
 * The instance must outlive its applications and is serialized with their
 * replicas. An exception aborts an admission or commit before persistence; one during a rebuild of the view leaves
 * the rebuild where it was.
 */
template <std::size_t Fields = device_limits::fields, std::size_t Words = device_limits::payload_words,
          std::size_t Events = device_limits::events, std::size_t Targets = device_limits::targets,
          std::size_t Captures = device_limits::captures>
class JsGame {
  public:
    /// A class's state: its values at their widths and offsets (tet/docs/state-layout.md#packing).
    using State = std::array<std::uint8_t, device_limits::state_bytes>;
    using Payload = WordPayload<Words>;
    // 24 KiB on the MCU. Host words are wider; this is an arena budget only,
    // not a claim about whole-device RAM (bindings and replicas add overhead).
    static constexpr std::size_t arena_bytes = 6144 * sizeof(JSWord);
    /// Words of a partial-root runtime record after its code; see `device_limits::record_words`.
    static constexpr std::size_t record_words = device_limits::record_words;
    using RecordWords = std::span<std::uint32_t, record_words>;

    /// What a partial-root runtime record runs: a class event, the root's rule for a request, a reaction to a
    /// timeline event, or by transaction type the responder's rule and the initiator's actions when it settled or
    /// failed.
    enum class Entry : std::uint8_t { Event, Request, Reaction, Respond, Settled, Failed };

    /**
     * @brief One partial-root runtime input: an event code, a request type or a timeline event type, and the record's
     * words.
     *
     * `words` are what follows the code in the record: recorded inputs, recorded reads and, for a timed entry, the
     * game time; exactly as many as the entry declares.
     */
    struct Call {
        Entry entry = Entry::Event;
        std::uint32_t code = 0;
        std::span<const std::uint32_t> words{};
    };

    /// Applied: `state` changed. Refused: an invalid call or a false guard. Failed: the action broke a bound.
    enum class Outcome : std::uint8_t { Applied, Refused, Failed };

    /// What `execute` runs: the guard, then the action; the guard alone (`Applied` when it holds, the state
    /// unchanged); or the action alone, as a responder runs its rule's action after it moved the legs.
    enum class Phases : std::uint8_t { Both, Guard, Action };

    /// What makes a class event: its device's hardware or schedule (`None`), or a neighbor entering or leaving the
    /// event's neighbor binding (`onEnter`, `onLeave`).
    enum class Encounter : std::uint8_t { None, Enter, Leave };

    /// An `onEnter` or `onLeave` event of the class: its code, which, and the binding it watches.
    struct Trigger {
        std::uint32_t code = 0;
        Encounter kind = Encounter::Enter;
        NeighborQuery query{};
    };

    /// A tick of the class: its code, made by the runtime every `period` ms of game time; a merged run of its firings
    /// spans at most `max_merge` ms, and only if the verifier found it `mergeable`.
    struct Tick {
        std::uint32_t code = 0;
        std::uint32_t period = 0;
        std::uint32_t max_merge = 0;
        bool mergeable = false;
    };

    /// A physical field's declared range: a polled value is clamped to it.
    struct PhysicalRange {
        std::uint32_t min = 0;
        std::uint32_t max = 0;
    };

    struct Check {
        JsGame* game;
        bool admission = false;
        explicit operator bool() const {
            return true;
        }

        bool operator()(const State& state, const Payload& payload, const ExecutionContext& context) const {
            // A card report rides in its host's history and is never executed.
            if (CardReport::marks(payload[0]))
                return CardReport::decode(payload).has_value();

            // A timeline event without a reaction only raises the number its history holds.
            if (TimelineEventMark::marks(payload[0]))
                return game->valid_timeline_event(payload) && payload[1] > game->timeline_events(state);

            // A merged run's firings were decided as the device made them; `Execute` checks each as the operation it
            // stands for.
            if (RunMark::marks(payload[0]))
                return game->valid_run(payload);

            if (!game->valid_payload(payload))
                return false;

            if (admission && !game->m_events[payload[0] - 1].reject_on_submit)
                return true;

            // Local effects are final: the device's guard decided the event when it was made, and a commit carries
            // the authority's verdict on its tentative part.
            if (game->m_split && !admission)
                return !context.dropped && !context.discarded;

            auto candidate = state;
            return game->run(candidate, payload, context, 0);
        }
    };

    struct Execute {
        JsGame* game;
        bool reconciliation = false;
        explicit operator bool() const {
            return true;
        }

        void operator()(State& state, const Payload& payload, const ExecutionContext& context) const {
            if (CardReport::marks(payload[0]))
                return;

            if (TimelineEventMark::marks(payload[0])) {
                if (game->valid_timeline_event(payload) && payload[1] > game->timeline_events(state))
                    store_value(state, game->timeline_placement(), payload[1]);

                return;
            }

            // Each firing as the replica runs one operation alone: its merge path when late or its check fails.
            if (RunMark::marks(payload[0])) {
                const Check check{.game = game};
                const Execute apply{.game = game};
                const Execute merge{.game = game, .reconciliation = true};

                game->each_firing(payload, [&](const Payload& firing) {
                    if (context.late || !check(state, firing, context))
                        merge(state, firing, context);
                    else
                        apply(state, firing, context);
                });

                return;
            }

            if (!game->m_split) {
                game->run(state, payload, context, reconciliation ? 2 : 1);
                return;
            }

            // Its final part always; its global writes only while they hold, otherwise its merge action, unless the
            // authority skipped it. A reaction's guard is inside its action, which its phase 2 runs again.
            if (!reconciliation) {
                game->run(state, payload, context, 1, Writes::Split);
                return;
            }

            // The merge action belongs to the same event: it reads the state before the final part.
            const auto reaction = game->m_events[payload[0] - 1].entry == Entry::Reaction;
            const auto before = state;
            game->run(state, payload, context, 1, Writes::Final);

            if (!context.discarded && !reaction)
                game->run(state, payload, context, 2, Writes::Global, &before);
        }
    };

    struct Resolve {
        JsGame* game;
        explicit operator bool() const {
            return true;
        }

        std::optional<StableContribution> operator()(const Payload& payload) const {
            if (CardReport::marks(payload[0]))
                return CardReport::decode(payload) ? std::optional(StableContribution{}) : std::nullopt;

            if (TimelineEventMark::marks(payload[0]))
                return game->valid_timeline_event(payload) ? std::optional(StableContribution{}) : std::nullopt;

            if (RunMark::marks(payload[0]))
                return game->valid_run(payload) ? std::optional(StableContribution{}) : std::nullopt;

            if (!game->valid_payload(payload))
                return std::nullopt;

            return game->m_events[payload[0] - 1].stable;
        }
    };

    struct App {
        State initial;
        Check check;
        Execute apply;
        Execute reconcile;
        Resolve resolve_stable;
        Check admit;
        bool requires_initialization = true;
        bool owner_scoped = false;
        bool keeps_final = false; ///< See `Application::keeps_final`.
    };

    /// Code of one registration phase, read only when that phase is evaluated; empty for none.
    using CodeReader = std::function<std::string()>;

    /**
     * @param logic Generated game logic. It may register only logic: configure, field, target, event,
     * captureDefinition and install. Registration of logic is sealed before the device adapter runs.
     * @param adapter Device adapter, if any. It may register only `adapter` and `renderer`.
     * @throws std::runtime_error If either throws, calls the other phase's exports, or the logic is incomplete.
     */
    JsGame(const std::string& logic, const std::optional<std::string>& adapter, std::size_t memory_limit = arena_bytes)
        : JsGame(CodeReader([&] { return logic; }), adapter ? CodeReader([&] { return *adapter; }) : CodeReader(),
                 memory_limit) {}

    /// Reads each phase's code just before evaluating it, so that only one is held in RAM at a time.
    JsGame(const CodeReader& logic, const CodeReader& adapter, std::size_t memory_limit = arena_bytes) {
        m_machine.setMemoryLimit(memory_limit);
        m_machine.initialize();
        m_machine.setWatchdogTimeout(std::chrono::milliseconds(2000));
        m_machine.setWatchdogHandler([] { return true; });
        m_machine.newModule("tet-bayou", [&](jac::Module& module) { install(module); });
        m_machine.eval(logic(), "logic.js");

        if (!m_configured || !m_handler)
            throw std::runtime_error("incomplete Bayou game logic");

        m_phase = Phase::Adapter;

        if (adapter)
            m_machine.eval(adapter(), "adapter.js");

        m_phase = Phase::Sealed;
        m_machine.setWatchdogTimeout(std::chrono::milliseconds(100));
    }

    JsGame(const JsGame&) = delete;
    JsGame& operator=(const JsGame&) = delete;

    /// Class code the logic configured: its index in the package plus one.
    std::uint32_t class_id() const {
        return m_class_id;
    }

    bool owner_scoped() const {
        return m_owner_scoped;
    }

    std::size_t field_count() const {
        return m_field_count;
    }

    std::size_t target_count() const {
        return m_target_count;
    }

    std::size_t event_count() const {
        return m_event_count;
    }

    /// The execution ABI the logic declared: 1 runs on Bayou replicas, 2 in the partial-root runtime.
    std::uint32_t abi() const {
        return m_abi;
    }

    /// This class's own LVar components, one a slot, kept in the state after its scalar fields (partial-root
    /// runtime).
    std::size_t component_count() const {
        return m_component_count;
    }

    /// Component `index`, in the order the state keeps them.
    ComponentDescription component(std::size_t index) const {
        const auto [target, slot] = component_of(index);
        return {.code = m_target_definitions[target].field.code,
                .kind = m_lvars[target].kind,
                .slot = m_lvars[target].first + slot};
    }

    /**
     * Value `index` of `state`, read at its width and offset: scalar field `index`, or past the fields own component
     * `index - field_count()`, the order in which records and frames still carry values as words. An id field's
     * 6-byte id is cut to its low word here: rules read it whole (`operand`), and its range is its width
     * (tet/docs/state-layout.md#ids-since-i1a).
     */
    std::uint32_t value(const State& state, std::size_t index) const {
        return static_cast<std::uint32_t>(load_value(state, placement(index)));
    }

    /// Writes value `index` of `state`; false, and nothing written, if `value` does not fit its width.
    bool assign(State& state, std::size_t index, std::uint64_t value) const {
        return store_value(state, placement(index), value);
    }

    /// Where value `index` lies in the state: a scalar field ends where the next begins, being packed in order.
    Placement placement(std::size_t index) const {
        if (index >= m_field_count) {
            const auto [target, slot] = component_of(index - m_field_count);
            return component_placement(m_lvars[target], slot);
        }

        const std::size_t end = index + 1 < m_field_count ? m_fields[index + 1].offset : m_field_bytes;
        return {.offset = m_fields[index].offset, .width = static_cast<std::uint8_t>(end - m_fields[index].offset)};
    }

    /// Bytes of the scalar fields, hidden ones included: the own components or the timeline number start here.
    std::size_t field_bytes() const {
        return m_field_bytes;
    }

    /// Bytes of this class's state; the rest of a `State` stays zero.
    std::size_t state_bytes() const {
        return m_state_bytes + (has_timeline_events() ? 2 : 0);
    }

    /// Whether this class has a reaction to timeline event `type` (partial-root runtime).
    bool reacts(std::uint32_t type) const {
        return find(Entry::Reaction, type).has_value();
    }

    /// Whether this class is the root class with a rule for request `type` (partial-root runtime).
    bool rules(std::uint32_t type) const {
        return find(Entry::Request, type).has_value();
    }

    /**
     * Data words of request `type` (`Entry::Request`) or timeline event `type` (`Entry::Reaction`), or nothing if the
     * class does not know the type: the root class's rule gives a request's, a sender's layout otherwise; every class
     * registers every timeline event's (partial-root runtime). What frame decoders need, as frames carry no data
     * counts.
     */
    std::optional<std::size_t> data_words(Entry entry, std::uint32_t type) const {
        if (entry == Entry::Request) {
            if (const auto rule = find(Entry::Request, type))
                return m_events[*rule].input_words;
        }

        return entry == Entry::Event ? std::nullopt : message_words(entry, type);
    }

    /// Scalar field `index` (a state index): its code and scope.
    FieldDescription field(std::size_t index) const {
        return describe(m_fields.at(index));
    }

    /// Monotonic field `index` (a ledger target): its code and scope.
    FieldDescription target(std::size_t index) const {
        return describe(m_target_definitions.at(index));
    }

    /// Monotonic field `index` as a partial-root runtime LVar.
    LvarDescription lvar_description(std::size_t index) const {
        if (m_abi != partial_abi || index >= m_target_count)
            throw std::out_of_range("no such LVar");

        const auto& lvar = m_lvars[index];
        return {.field = target(index),
                .kind = lvar.kind,
                .first = lvar.first,
                .slots = lvar.slots,
                .max = m_target_definitions[index].field.bounds.max};
    }

    /// Game with a full root: the largest timeline event number a history's `state` holds, a hidden u16 after the
    /// scalar fields.
    std::uint32_t timeline_events(const State& state) const {
        return has_timeline_events() ? static_cast<std::uint32_t>(load_value(state, timeline_placement())) : 0;
    }

    /**
     * Game with a full root, device: timeline event `number` of `type` with `data` as an operation of the device's own
     * history. With a reaction it is the reaction's code, the number, the data, the physical values it reads from
     * `reads` and, if the reaction schedules, `game_time`; without one, or when its poll fails, a `TimelineEventMark`.
     * Nothing if this class does not know the timeline event, `data` does not match its layout, or the reaction reads
     * and there is no `reads`.
     */
    std::optional<Payload> timeline_event(std::uint32_t number, std::uint32_t type, std::span<const std::uint32_t> data,
                                          std::uint32_t game_time, const Reads* reads = nullptr) const {
        const auto words = message_words(Entry::Reaction, type);

        if (m_abi != bayou_abi || number == 0 || !words || *words != data.size())
            return std::nullopt;

        Payload out{};
        const auto index = find(Entry::Reaction, type);
        const Payload mark{TimelineEventMark::marker | type, number};

        if (!index)
            return mark;

        const auto& event = m_events[*index];

        if (event.input_words != data.size() + 1 + event.observed || (event.observed && !reads))
            return std::nullopt;

        out[0] = static_cast<std::uint32_t>(*index + 1);
        out[1] = number;
        std::copy(data.begin(), data.end(), out.begin() + 2);

        // A failed poll skips the reaction, as under a partial root: the history still holds the timeline event.
        try {
            record_reads(event, out, {}, game_time, reads);
        } catch (const std::runtime_error&) {
            return mark;
        }

        if (event.timed)
            out[event.input_words + 1u] = game_time;

        return valid_payload(out) ? std::optional(out) : std::nullopt;
    }

    App application() {
        return {.initial = {},
                .check = {.game = this},
                .apply = {.game = this},
                .reconcile = {.game = this, .reconciliation = true},
                .resolve_stable = {.game = this},
                .admit = {.game = this, .admission = true},
                .owner_scoped = m_owner_scoped,
                .keeps_final = m_split && m_reconciliation == Reconciliation::Never};
    }

    /**
     * How the full root may reconcile this class's local state (the package's `remoteReconciliation`). Except under
     * `Always` an event's local part is final: replicas apply its local writes once, in the device's order, and its
     * global writes only while they hold; the authority judges its global part at commit (`judge`). Set once after
     * loading, before any replica uses the application. See tet/docs/neighborhood-interactions.md#local-effects-are-final.
     */
    void reconcile_remotely(Reconciliation reconciliation) {
        m_reconciliation = reconciliation;
        m_split = reconciliation != Reconciliation::Always && m_abi == bayou_abi;
    }

    Reconciliation reconciliation() const {
        return m_reconciliation;
    }

    /// Whether an event's local part is final, and only its global writes are judged at commit.
    bool splits() const {
        return m_split;
    }

    /**
     * The authority's verdict on an event it commits onto `state`, the committed state: whether its tentative part
     * fails there, so that every replica drops its global writes and runs its merge action. The event's guard is
     * evaluated again, its global reads (`observe.global`) answered by `reads` with the committed values, and its action
     * must keep its global writes within bounds. Its local writes were decided when it was made and do not count. Only
     * an event of a class that splits is judged; anything else is never dropped.
     */
    bool judge(const State& state, const Payload& payload, const ExecutionContext& context, const Reads* reads) {
        // A merged run has no tentative part: its ticks write no global field and have no merge action.
        if (!m_split || CardReport::marks(payload[0]) || TimelineEventMark::marks(payload[0]) ||
            RunMark::marks(payload[0]) || !valid_payload(payload))
            return false;

        auto candidate = state;
        m_judged = reads;
        const struct Reset {
            JsGame& game;
            ~Reset() {
                game.m_judged = nullptr;
            }
        } reset{*this};

        return !run(candidate, payload, context, 0, Writes::Split) || m_global_failed;
    }

    // Resolve each owner's setup independently. The loaded class never retains
    // a device's baseline, setup row, MAC or external environment values.
    State initial(const SetupContext& setup = {}, std::span<const SetupEntry> external = {}) const {
        State result{};
        for (std::size_t i = 0; i < m_field_count; ++i)
            store_value(result, placement(i), setup_value(m_fields[i], setup, external));

        // A class's own LVar components follow (partial-root runtime). A local monotonic field is its own only
        // component and starts from its setup; a component of an environment field starts at 0, the root's start value
        // being apart.
        for (std::size_t i = 0; i < m_target_count; ++i) {
            const auto& lvar = m_lvars[i];
            if (lvar.component != no_component && !m_target_definitions[i].external)
                store_value(result, component_placement(lvar, 0),
                            setup_value(m_target_definitions[i], setup, external));
        }

        return result;
    }

    const auto& targets() const {
        return m_targets;
    }

    std::array<std::uint32_t, Targets> initial_targets(const SetupContext& setup = {},
                                                       std::span<const SetupEntry> external = {}) const {
        std::array<std::uint32_t, Targets> result{};
        for (std::size_t i = 0; i < m_target_count; ++i)
            result[i] = setup_value(m_target_definitions[i], setup, external);

        return result;
    }

    // Three identity words, the initial state's bytes four a word (little endian) and the monotonic fields' setup
    // values. Pass this to NativeJournal's SetupWords parameter. The cache's existing 64-bit object identity is local
    // journal metadata; it is not added to Bayou packets.
    static constexpr std::size_t state_words = device_limits::state_bytes / 4;
    static constexpr std::size_t setup_words = 3 + state_words + Targets;

    template <class Journal, class ReplicaType>
    bool recover(Journal& journal, ReplicaType& replica, std::uint64_t package_id, std::uint32_t class_id,
                 const SetupContext& setup = {}, std::span<const SetupEntry> external = {}) {
        if (class_id != m_class_id)
            return false;

        return journal.recover(
            replica,
            [&](std::span<std::uint32_t, setup_words> words) {
                words[0] = static_cast<std::uint32_t>(package_id);
                words[1] = static_cast<std::uint32_t>(package_id >> 32);
                words[2] = class_id;
                const auto state = initial(setup, external);
                const auto stable = initial_targets(setup, external);
                for (std::size_t i = 0; i < state_words; ++i)
                    words[3 + i] = static_cast<std::uint32_t>(
                        load_value(state, {.offset = static_cast<std::uint8_t>(4 * i), .width = 4}));

                std::copy(stable.begin(), stable.end(), words.begin() + 3 + state_words);
                return true;
            },
            [&](ReplicaType& target, std::span<const std::uint32_t, setup_words> words) {
                if (words[0] != static_cast<std::uint32_t>(package_id) ||
                    words[1] != static_cast<std::uint32_t>(package_id >> 32) || words[2] != class_id)
                    return false;

                State state{};
                std::array<std::uint32_t, Targets> stable{};
                for (std::size_t i = 0; i < state_words; ++i)
                    store_value(state, {.offset = static_cast<std::uint8_t>(4 * i), .width = 4}, words[3 + i]);

                std::copy_n(words.begin() + 3 + state_words, Targets, stable.begin());
                for (std::size_t i = 0; i < m_field_count; ++i) {
                    const auto value = load_value(state, placement(i));
                    if (value < m_fields[i].field.bounds.min || value > m_fields[i].field.bounds.max)
                        return false;
                }

                if (std::any_of(state.begin() + static_cast<std::ptrdiff_t>(m_field_bytes), state.end(),
                                [](std::uint8_t byte) { return byte != 0; }))
                    return false;

                for (std::size_t i = m_target_count; i < Targets; ++i) {
                    if (stable[i] != 0)
                        return false;
                }

                if (!target.initialize(state, stable))
                    return false;

                return true;
            });
    }

    /**
     * Device adapters record input words once; replay never invokes them. The event translation function (the
     * `adapter` export) is called as `adapter(event, now)` and can read the device's game time; a timed event records
     * that game time. A guest class's event translation function runs on a host during a visit and is called as
     * `adapter(event, now, host)`, where `host` is the host's owner id.
     */
    std::optional<Payload> input(const std::string& event, const State& state, DeviceTime time,
                                 std::optional<std::uint32_t> host = std::nullopt, const Reads* reads = nullptr) {
        if (!m_adapter)
            return std::nullopt;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto snapshot = state;
        Invocation active(*this, snapshot, time.game);
        m_machine.resetWatchdog();
        const auto values = host ? m_adapter->template call<jac::Array>(event, static_cast<double>(time.now),
                                                                        static_cast<double>(*host))
                                 : m_adapter->template call<jac::Array>(event, static_cast<double>(time.now));
        if (values.length() == 0)
            return std::nullopt;

        if (values.length() > Words)
            throw std::runtime_error("event translation input exceeds packet capacity");

        Payload payload{};
        for (std::uint32_t i = 0; i < values.length(); ++i)
            payload[i] = word(values.template get<double>(i));

        if (payload[0] == 0 || payload[0] > m_event_count)
            throw std::runtime_error("invalid event payload from the event translation function");

        // The device's global reads follow the inputs, which the event translation function cannot supply.
        const auto& made = m_events[payload[0] - 1];
        const auto observed = record_reads(made, payload, state, time.game, reads);

        // Recorded times follow the inputs; the event translation function cannot supply them, nor make a reaction.
        if (!valid_payload(payload) || made.entry != Entry::Event || made.encounter != Encounter::None ||
            made.period != 0 ||
            ((reserved_words(payload) || observed) && values.length() > 1u + made.input_words - made.observed))
            throw std::runtime_error("invalid event payload from the event translation function");

        return record_time(payload, time.game);
    }

    /**
     * Write the game time into a timed event's time word; any other payload is returned unchanged.
     * Every local submission passes through `record`, so the recorded time is always the creating device's.
     */
    Payload record_time(Payload payload, std::uint32_t game_time) const {
        if (const auto index = recorded_time_word(payload); index < Words)
            payload[index] = game_time;

        return payload;
    }

    /**
     * Write what the creating device records: its game time into a timed event, and, in a pausable game, which
     * discards events made while paused, the session clock into every event. See tet/docs/runtime.md#paused-events.
     */
    Payload record(Payload payload, std::uint32_t game_time, TimePoint session_time) const {
        payload = record_time(payload, game_time);

        if (const auto index = creation_word(payload); index < Words)
            payload[index] = session_time;

        return payload;
    }

    /**
     * Every event records the session clock at its creation, in the word after its inputs and its game time, so an
     * authority can tell whether the run was paused then. Called once after loading, for pausable games.
     * @throws std::runtime_error If an event leaves no word for it.
     */
    void record_creation() {
        for (std::size_t i = 0; i < m_event_count; ++i) {
            const auto& event = m_events[i];
            if (event.entry == Entry::Event && event.input_words + 2u + event.timed > Words)
                throw std::runtime_error("an event leaves no payload word for its creation time");
        }

        m_creation = true;
    }

    bool records_creation() const {
        return m_creation;
    }

    /// Calls into the game logic's event handler so far, guards and actions each counted; for measuring replay work.
    std::uint64_t logic_calls() const {
        return m_logic_calls;
    }

    /// Session clock at which a valid event was created, in a game that records it; a merged run's first period's.
    std::optional<TimePoint> created(const Payload& payload) const {
        if (RunMark::marks(payload[0]))
            return m_creation && valid_run(payload) ? std::optional<TimePoint>(payload[2]) : std::nullopt;

        const auto index = creation_word(payload);
        if (index == Words)
            return std::nullopt;

        return payload[index];
    }

    /// Whether any event makes a stable (irreversible) contribution.
    bool has_stable_events() const {
        return std::any_of(m_events.begin(), m_events.begin() + m_event_count,
                           [](const Event& event) { return event.stable.authorization != Authorization::None; });
    }

    /**
     * The scheduled event that is due at this game time, as its device submits it: the one whose due-time field holds
     * the earliest nonzero time not after `game_time`, with its reads from `reads` (games with a full root). Its guard
     * and recorded time are checked like any event's. Without `reads` an event that reads is refused.
     */
    std::optional<Payload> due(const State& state, std::uint32_t game_time, const Reads* reads) const {
        const auto found = due(state, game_time);

        if (!found || m_abi != bayou_abi)
            return found;

        return made((*found)[0], state, game_time, reads);
    }

    /**
     * Game with a full root: tick `code` firing at `game_time`, as its device submits it, its reads from `reads`.
     * Nothing if `code` is no tick or a read is out of its range.
     */
    std::optional<Payload> tick(std::uint32_t code, const State& state, std::uint32_t game_time,
                                const Reads& reads) const {
        if (m_abi != bayou_abi || code == 0 || code > m_event_count || m_events[code - 1].period == 0)
            return std::nullopt;

        return made(code, state, game_time, &reads);
    }

    /**
     * Game with a full root, device: `count` periods of `firings`, ticks of period `period` as `tick` made them, as
     * one operation of its own history (`RunMark`); `created` is the session clock at the first period. Nothing if
     * `count` is under 2 or they do not fit one payload, or a firing is no such tick, or records a time.
     */
    std::optional<Payload> merged(std::uint32_t count, std::uint32_t period, TimePoint created,
                                  std::span<const Payload> firings) const {
        if (count < 2 || count > 0xffff || firings.empty())
            return std::nullopt;

        Payload out{RunMark::marker | count, period, m_creation ? created : 0};
        std::size_t at = RunMark::header;

        for (const auto& firing : firings) {
            if (!valid_payload(firing) || m_events[firing[0] - 1].period != period || m_events[firing[0] - 1].timed)
                return std::nullopt;

            const auto words = std::size_t{m_events[firing[0] - 1].input_words};

            if (at + 1 + words > Words)
                return std::nullopt;

            std::copy_n(firing.begin(), 1 + words, out.begin() + static_cast<std::ptrdiff_t>(at));
            at += 1 + words;
        }

        return valid_run(out) ? std::optional(out) : std::nullopt;
    }

    /**
     * Game with a full root, device: applies `payload` to `state` in RAM as its history would admit it, its guard and
     * every write within bounds. False, `state` unchanged, if it would be refused.
     */
    bool applies(State& state, const Payload& payload, const ExecutionContext& context) {
        return run(state, payload, context, 0);
    }

    /**
     * Game with a full root: one period's firings of a valid merged run, each a tick's payload, into `out`; the number
     * of periods, or 0 if `payload` is no valid run.
     */
    std::uint32_t firings(const Payload& payload, std::vector<Payload>& out) const {
        out.clear();
        return decode_run(payload, out) ? payload[0] & 0xffff : 0;
    }

    /**
     * Game with a full root: the `onEnter` or `onLeave` event `code` for neighbor `owner`, as its device submits it:
     * its binding is that neighbor, whichever is nearest, and its other reads come from `reads`. Nothing if `code` is
     * no such event or a read is out of its range.
     */
    std::optional<Payload> encounter(std::uint32_t code, DeviceId owner, const State& state, std::uint32_t game_time,
                                     const Reads& reads) const {
        if (m_abi != bayou_abi || code == 0 || code > m_event_count ||
            m_events[code - 1].encounter == Encounter::None)
            return std::nullopt;

        const Forced forced(reads, owner);
        return made(code, state, game_time, &forced);
    }

    /// The scheduled event due at this game time, by its code alone; see `due` with reads.
    std::optional<Payload> due(const State& state, std::uint32_t game_time) const {
        std::optional<Payload> out;
        std::uint32_t earliest = 0;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            const auto field = m_events[i].due_field;
            if (field == no_due_field)
                continue;

            const auto at = value(state, field);
            if (at == 0 || at > game_time || (out && at >= earliest))
                continue;

            out = Payload{static_cast<std::uint32_t>(i + 1)};
            earliest = at;
        }

        return out;
    }

    bool has_renderer() const {
        return m_renderer.has_value();
    }

    /**
     * Renderer sees a read-only snapshot and cannot emit replicated mutations. It is called as
     * `renderer(paused, now, guestType, guestId, guestRefused)`, the last three undefined while no guest is on the
     * reader, and `guestId` and `guestRefused` while unknown. The pause, `now`, the guest and the game time are
     * presentation context only; actions and replay never receive them. The strings are made once per engine, so a
     * frame allocates nothing in JS.
     */
    std::string render(const State& state, bool paused, DeviceTime time, const std::optional<Guest>& guest = {}) {
        if (!m_renderer || m_state)
            throw std::runtime_error("renderer unavailable or recursive game invocation");

        auto snapshot = state;
        Invocation active(*this, snapshot, time.game);
        m_machine.resetWatchdog();
        const auto none = jac::Value::undefined(m_machine.context());

        if (!guest)
            return m_renderer->template call<std::string>(paused, static_cast<double>(time.now), none, none, none);

        const auto id = guest->id ? jac::Value::from(m_machine.context(), static_cast<double>(*guest->id)) : none;
        const auto refused = guest->refused.empty() ? none : interned(guest->refused);
        return m_renderer->template call<std::string>(paused, static_cast<double>(time.now), interned(name(guest->type)),
                                                      id, refused);
    }

    /**
     * Partial-root runtime: hardware input as a complete event record in `out`, or nothing if the event translation
     * function (the `adapter` export) ignores it. It returns the event code and its inputs as for `input`; the device
     * then records its reads and, for a timed event, its game time. Replay never calls it.
     * @throws std::runtime_error If the event translation function returns an invalid event or supplies words that
     * the device records.
     */
    std::optional<Call> input(const std::string& event, const State& state, DeviceTime time, const Reads& reads,
                              RecordWords out) {
        if (!m_adapter)
            return std::nullopt;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        std::uint32_t code = 0;
        {
            auto snapshot = state;
            Invocation active(*this, snapshot, time.game);
            m_machine.resetWatchdog();
            const auto values = m_adapter->template call<jac::Array>(event, static_cast<double>(time.now));
            if (values.length() == 0)
                return std::nullopt;

            code = word(values.template get<double>(0u));
            if (code == 0 || code > m_event_count || m_events[code - 1].encounter != Encounter::None ||
                m_events[code - 1].period != 0 || values.length() - 1 > adapter_words(m_events[code - 1]))
                throw std::runtime_error("invalid event payload from the event translation function");

            for (std::uint32_t i = 1; i < values.length(); ++i)
                out[i - 1] = word(values.template get<double>(i));

            std::fill(out.begin() + (values.length() - 1), out.begin() + adapter_words(m_events[code - 1]), 0u);
        }

        // Outside the invocation: the reads may call the poll function.
        const auto call = complete(code, state, time.game, reads, out);

        if (!call)
            throw std::runtime_error("invalid event payload from the event translation function");

        return call;
    }

    /**
     * Partial-root runtime: the scheduled event due at this game time as a complete record in `out`, as `due` finds it.
     * A due event records no inputs from the event translation function, only its reads and its game time.
     */
    std::optional<Call> due(const State& state, std::uint32_t game_time, const Reads& reads, RecordWords out) const {
        const auto payload = due(state, game_time);
        if (!payload)
            return std::nullopt;

        return complete((*payload)[0], state, game_time, reads, out);
    }

    /// Partial-root runtime: the class's `onEnter` and `onLeave` events, in code order.
    std::vector<Trigger> triggers() const {
        std::vector<Trigger> out;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            if (m_events[i].encounter == Encounter::None)
                continue;

            const auto* binding = first_binding(m_events[i]);
            out.push_back(
                {.code = static_cast<std::uint32_t>(i + 1), .kind = m_events[i].encounter, .query = query(*binding)});
        }

        return out;
    }

    /// Partial-root runtime: the class's ticks, in code order.
    std::vector<Tick> ticks() const {
        std::vector<Tick> out;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            if (m_events[i].period != 0)
                out.push_back({.code = static_cast<std::uint32_t>(i + 1),
                               .period = m_events[i].period,
                               .max_merge = m_events[i].max_merge,
                               .mergeable = m_events[i].mergeable});
        }

        return out;
    }

    /**
     * Partial-root runtime: tick `code` firing at `game_time`, as a complete record in `out`: its binding is the nearest
     * match, and its reads and game time are recorded as for any event. Nothing if `code` is no tick or a word is out of
     * its range.
     */
    std::optional<Call> tick(std::uint32_t code, const State& state, std::uint32_t game_time, const Reads& reads,
                             RecordWords out) const {
        if (code == 0 || code > m_event_count || m_events[code - 1].period == 0)
            return std::nullopt;

        return complete(code, state, game_time, reads, out);
    }

    /// Physical fields the class declares, in index order.
    std::size_t physical_count() const {
        return m_physical_count;
    }

    /// Whether the device adapter registered a poll function (`definePoll`).
    bool polls() const {
        return m_poller.has_value();
    }

    /**
     * Partial-root runtime: the poll function's physical state into `out` (`physical_count()` words), each value
     * clamped to its declared range, a Flag's `true` read as 1. It sees `sensors` and the device clock only: no state,
     * info or game time. Replay never calls it.
     * @throws std::runtime_error If there is no poll function, it throws, or it returns something other than a number
     * for each field.
     */
    void poll(std::uint64_t now, const Sensors& sensors, std::span<std::uint32_t> out) {
        if (!m_poller || m_state || m_sensors || out.size() < m_physical_count)
            throw std::runtime_error("no poll function, or a recursive game invocation");

        m_sensors = &sensors;
        const struct Reset {
            JsGame& game;
            ~Reset() {
                game.m_sensors = nullptr;
            }
        } reset{*this};

        m_machine.resetWatchdog();
        const auto values = m_poller->template call<jac::Array>(static_cast<double>(now));

        if (values.length() != m_physical_count)
            throw std::runtime_error("the poll function gave the wrong number of values");

        for (std::uint32_t i = 0; i < m_physical_count; ++i) {
            const auto value = values.template get<double>(i);
            const auto& range = m_physical[i];

            if (std::isnan(value))
                throw std::runtime_error("the poll function gave a value that is not a number");

            out[i] = value <= range.min   ? range.min
                     : value >= range.max ? range.max
                                          : static_cast<std::uint32_t>(std::floor(value));
        }
    }

    /**
     * Partial-root runtime: the `onEnter` or `onLeave` event `code` for neighbor `owner`, as a complete record in
     * `out`: its binding is that neighbor, whichever is nearest, and its other reads and game time are recorded as for
     * any event. Nothing if `code` is no such event or a word is out of its range.
     */
    std::optional<Call> encounter(std::uint32_t code, DeviceId owner, const State& state, std::uint32_t game_time,
                                  const Reads& reads, RecordWords out) const {
        if (code == 0 || code > m_event_count || m_events[code - 1].encounter == Encounter::None)
            return std::nullopt;

        const Forced forced(reads, owner);
        return complete(code, state, game_time, forced, out);
    }

    /**
     * Partial-root runtime: the reaction to timeline event `type`, as the record its device replays, or nothing if this
     * class does not react to it. `words` are the timeline event's data, then the physical values the reaction reads: a
     * device applying the timeline event gives the data alone and `reads`, which supply the physical values; a
     * replaying one gives both, as its `L` record holds them. A reaction that schedules records the device's game time
     * when it applied the timeline event.
     */
    std::optional<Call> reaction(std::uint32_t type, std::span<const std::uint32_t> words, std::uint32_t game_time,
                                 RecordWords out, const Reads* reads = nullptr) const {
        return typed(Entry::Reaction, type, words, game_time, out, reads);
    }

    /**
     * Partial-root runtime: the responder's rule for an offer of transaction `type`, as the record its device replays,
     * or nothing if this class does not respond to it. `words` are the offer's data, then the physical values the rule
     * reads, as for `reaction`: data alone with `reads` when the device answers the offer, both when it replays its `A`
     * record.
     */
    std::optional<Call> respond(std::uint32_t type, std::span<const std::uint32_t> words, RecordWords out,
                                const Reads* reads = nullptr) const {
        return typed(Entry::Respond, type, words, 0, out, reads);
    }

    /// Partial-root runtime: the initiator's action when transaction `type` settled (`Entry::Settled`) or failed
    /// (`Entry::Failed`), reading its data; nothing if the class declares none.
    std::optional<Call> outcome(Entry entry, std::uint32_t type, std::span<const std::uint32_t> data,
                                RecordWords out) const {
        if (entry != Entry::Settled && entry != Entry::Failed)
            return std::nullopt;

        return typed(entry, type, data, 0, out, nullptr);
    }

    /// Partial-root runtime: the transaction sides this class takes, in registration order (type, then role).
    std::span<const TransactionSide> transactions() const {
        return std::span(m_transactions).first(m_transaction_count);
    }

    /// Partial-root runtime: this class's side `role` of transaction `type`, if it takes it.
    const TransactionSide* transaction(std::uint32_t type, TransactionRole role) const {
        for (const auto& side : transactions()) {
            if (side.type == type && side.role == role)
                return &side;
        }

        return nullptr;
    }

  private:
    /// A reaction, responder's rule or initiator's outcome action of `type` as a record; see `reaction`.
    std::optional<Call> typed(Entry entry, std::uint32_t type, std::span<const std::uint32_t> words,
                              std::uint32_t game_time, RecordWords out, const Reads* reads) const {
        const auto index = find(entry, type);

        if (!index)
            return std::nullopt;

        const auto& event = m_events[*index];
        const std::size_t data = event.input_words - event.observed;

        if (words.size() != event.input_words && (words.size() != data || !reads))
            return std::nullopt;

        std::copy(words.begin(), words.end(), out.begin());

        for (std::size_t i = 0; words.size() == data && i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture >= event.capture_begin &&
                observation.capture < event.capture_begin + event.capture_count)
                out[m_captures[observation.capture].payload_word - 1] = reads->physical(observation.code);
        }

        if (event.timed)
            out[event.input_words] = game_time;

        const auto recorded = out.first(event.input_words + std::size_t{event.timed});
        return Call{.entry = entry, .code = type, .words = recorded};
    }

  public:
    /// Partial-root runtime: the recorded inputs of a valid `call`, its words without the game time a timed entry ends
    /// with.
    std::span<const std::uint32_t> inputs(const Call& call) const {
        const auto index = find(call.entry, call.code);
        return index ? call.words.first(std::min<std::size_t>(call.words.size(), m_events[*index].input_words))
                     : call.words;
    }

    /**
     * Partial-root runtime: run one record on `state`, its guard and then its action, as the device or root that owns
     * the state.
     *
     * Random captures draw from `context` as in Bayou (owner identity and local sequence). LVar thresholds read
     * `reads`; requests, timeline events and LVar reads go to `effects` while the call runs (see `Effects`). A
     * contribution changes the class's own component words in `state`, so it is journaled with the record.
     * @throws std::runtime_error If this is not a partial-root runtime class, or the logic throws or times out; `state`
     * is then unchanged.
     */
    Outcome execute(State& state, const Call& call, const ExecutionContext& context, const Reads& reads,
                    Effects& effects, Phases phases = Phases::Both) {
        if (m_abi != partial_abi)
            throw std::runtime_error("not a partial-root runtime class");

        const auto index = find(call.entry, call.code);
        if (!index || !valid_words(m_events[*index], call.words))
            return Outcome::Refused;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto candidate = state;
        Invocation active(*this, candidate, std::nullopt, &state);
        m_entry = *index;
        m_words = call.words;
        m_context = context;
        m_reads = &reads;
        m_effects = &effects;
        m_valid = true;
        m_machine.resetWatchdog();
        ++m_logic_calls;
        const auto code = static_cast<std::uint32_t>(*index + 1);
        if (phases != Phases::Action && !m_handler->template call<bool>(code, 0))
            return Outcome::Refused;

        if (phases == Phases::Guard)
            return Outcome::Applied;

        m_mutable = true;
        ++m_logic_calls;
        if (!m_handler->template call<bool>(code, 1) || !m_valid)
            return Outcome::Failed;

        // A field keeps the units and the room its open transactions reserve.
        for (std::size_t i = 0; i < m_field_count; ++i) {
            const auto& bounds = m_fields[i].field.bounds;

            const auto at = value(candidate, i);

            if (!detail::within_setup_bounds(at, bounds) || at - bounds.min < outgoing(i) ||
                bounds.max - at < incoming(i))
                return Outcome::Failed;
        }

        state = candidate;
        return Outcome::Applied;
    }

  private:
    /// Logic registers first and is sealed before the device adapter runs, so the device adapter cannot add or replace
    /// logic.
    enum class Phase { Logic, Adapter, Sealed };

    /**
     * Which writes an action makes: all of them, all or nothing (`Whole`); its final part, and its global writes only
     * while all of them hold (`Split`); its final part alone (`Final`); or, as a merge action, global writes alone
     * (`Global`). See tet/docs/neighborhood-interactions.md#local-effects-are-final.
     */
    enum class Writes : std::uint8_t { Whole, Split, Final, Global };

    struct Definition {
        SetupField field{};
        bool external = false;
        bool readonly = false;
        FieldScope scope = FieldScope::Local;
        std::uint8_t offset = 0; ///< Its first byte in the state; it ends where the next field begins.
    };

    static constexpr std::uint16_t no_due_field = 0xffff;
    static constexpr std::uint16_t no_component = 0xffff;
    static constexpr std::size_t no_entry = static_cast<std::size_t>(-1);
    static constexpr std::uint32_t bayou_abi = 1;
    static constexpr std::uint32_t partial_abi = 2;

    /// An entry of the handler: a class event, or (partial-root runtime) a request rule or a reaction, after the
    /// events.
    struct Event {
        StableContribution stable{};
        std::uint16_t capture_begin = 0;
        std::uint16_t capture_count = 0;
        std::uint16_t input_words = 0;
        std::uint16_t observed = 0;             ///< Recorded reads among the input words, after the `adapter` export's.
        std::uint16_t due_field = no_due_field; ///< A scheduled event: the field holding its due game time.
        bool reject_on_submit = false;
        bool timed = false; ///< The word after the recorded inputs holds the game time of its creation.
        Encounter encounter = Encounter::None;
        Entry entry = Entry::Event;
        std::uint8_t type = 0;    ///< The request or timeline event type of a rule or reaction.
        std::uint32_t period = 0; ///< A tick: the runtime makes it every `period` ms of game time.
        std::uint32_t max_merge = 0; ///< A tick: the longest game time one merged run of it may span.
        bool mergeable = false;      ///< The verifier allows merging its consecutive firings into one record.
    };

    /// A monotonic field in the partial-root runtime: how it joins, its slots and where this class keeps its own
    /// component.
    struct Lvar {
        LvarKind kind = LvarKind::Counter;
        std::uint8_t width = 0;                 ///< Bytes of one slot's component.
        std::uint32_t first = 0;                ///< A KeyedCounter's first slot (key value); 0 otherwise.
        std::uint16_t slots = 1;                ///< A KeyedCounter's slots; 1 otherwise.
        std::uint16_t component = no_component; ///< State offset of this class's component at slot `first`.
    };

    /**
     * A recorded read: the device writes the word of capture `capture` when it creates the event. `code` is the field
     * code read, or for a binding (`Neighbor`) the class index bound. `slot` is a KeyedCounter's key value, a binding's
     * range, or for `NeighborValue` and `Heard` the capture code of the binding or read it belongs to.
     */
    struct Read {
        std::uint16_t capture = 0; ///< Index into the class's capture definitions.
        Observation kind = Observation::Environment;
        std::uint8_t slot_field = 0; ///< One plus the scalar field holding the slot; 0 for the literal `slot`.
        std::uint8_t where_count = 0;  ///< A binding's tests of advertised values, from `where_begin`.
        std::uint16_t where_begin = 0; ///< Index into `m_conditions`.
        std::uint32_t code = 0;
        std::uint32_t slot = 0;
    };

    /// Answers a binding with one given neighbor, and everything else as `base` does: what an `onEnter` or `onLeave`
    /// event reads.
    class Forced final : public Reads {
      public:
        Forced(const Reads& base, DeviceId owner) : m_base(base), m_owner(owner) {}

        std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const override {
            return m_base.lvar(code, slot);
        }

        std::uint32_t neighborhood(Observation aggregate, std::uint32_t code) const override {
            return m_base.neighborhood(aggregate, code);
        }

        DeviceId neighbor(const NeighborQuery&) const override {
            return m_owner;
        }

        std::uint32_t neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const override {
            return m_base.neighbor_value(owner, code, absent);
        }

        std::optional<std::uint32_t> heard(DeviceId owner) const override {
            return m_base.heard(owner);
        }

        std::optional<std::uint32_t> heard(Observation aggregate, std::uint32_t code) const override {
            return m_base.heard(aggregate, code);
        }

        std::optional<std::uint32_t> global(std::uint32_t code) const override {
            return m_base.global(code);
        }

        std::uint32_t physical(std::uint32_t index) const override {
            return m_base.physical(index);
        }

      private:
        const Reads& m_base;
        DeviceId m_owner;
    };

    /// One data element group of a request this class sends or a timeline event it emits, in capture-name order.
    struct Layout {
        Entry entry = Entry::Request; ///< Request, or Reaction for a timeline event.
        std::uint8_t type = 0;
        std::uint16_t count = 0;
        std::uint32_t min = 0;
        std::uint32_t max = 0;
    };

    // Clears borrowed transaction pointers even when JS throws or times out.
    class Invocation {
      public:
        /// @param game_time The device's game time, given only to event translation functions and renderers.
        /// @param before The state before the event, which its operands read; `state` itself when not given.
        Invocation(JsGame& game, State& state, std::optional<std::uint32_t> game_time = std::nullopt,
                   const State* before = nullptr)
            : m_game(game) {
            game.m_state = &state;
            game.m_before = before ? before : &state;
            game.m_game_time = game_time;
        }

        ~Invocation() {
            m_game.m_state = nullptr;
            m_game.m_before = nullptr;
            m_game.m_entry = no_entry;
            m_game.m_words = {};
            m_game.m_reads = nullptr;
            m_game.m_effects = nullptr;
            m_game.m_mutable = false;
            m_game.m_game_time.reset();
        }

      private:
        JsGame& m_game;
    };

    jac::MachineBase m_machine;
    std::optional<jac::Function> m_handler;
    std::optional<jac::Function> m_renderer;
    std::optional<jac::Function> m_adapter;
    std::optional<jac::Function> m_poller; ///< The device adapter's poll function, if it has one.
    std::vector<std::pair<std::string_view, jac::Value>> m_names; ///< Strings the renderer is given, made once.
    std::array<Definition, Fields> m_fields{};
    std::array<Definition, Targets> m_target_definitions{};
    std::array<Lattice, Targets> m_targets{};
    std::array<Lvar, Targets> m_lvars{};
    std::array<Event, Events> m_events{};
    std::array<RandomCapture, Captures> m_captures{};
    std::array<Read, Captures> m_observations{};
    std::array<NeighborCondition, Captures> m_conditions{}; ///< The `where` tests of every binding, by binding.
    std::array<Layout, Captures> m_layouts{};
    std::array<PhysicalRange, Fields> m_physical{};
    std::size_t m_field_count = 0;
    std::size_t m_target_count = 0;
    std::size_t m_component_count = 0;
    std::size_t m_state_bytes = 0; ///< The layout's bytes so far, checked against `device_limits::state_bytes`.
    std::size_t m_field_bytes = 0; ///< Where the scalar fields end.
    std::size_t m_event_count = 0; ///< Class events, the first entries.
    std::size_t m_entry_count = 0; ///< Events, then request rules and reactions.
    std::size_t m_capture_count = 0;
    std::size_t m_observation_count = 0;
    std::size_t m_condition_count = 0;
    std::size_t m_layout_count = 0;
    std::size_t m_physical_count = 0;
    /// The transaction sides this class takes; a class takes few, so a type's two sides fit with room to spare.
    std::array<TransactionSide, 16> m_transactions{};
    std::size_t m_transaction_count = 0;
    bool m_configured = false;
    Phase m_phase = Phase::Logic;
    bool m_owner_scoped = false;
    std::uint32_t m_class_id = 0;
    std::uint32_t m_abi = bayou_abi;
    State* m_state = nullptr;
    const State* m_before = nullptr; ///< The state before the running event: what its operands read (atomic events).
    std::size_t m_entry = no_entry;           ///< The entry running, while one runs.
    std::span<const std::uint32_t> m_words{}; ///< Its recorded words, after its code.
    const Reads* m_reads = nullptr;           ///< Set only while a partial-root runtime record runs.
    Effects* m_effects = nullptr;
    ExecutionContext m_context{};
    std::optional<std::uint32_t> m_game_time; ///< Set only while the `adapter` or `renderer` export runs.
    const Sensors* m_sensors = nullptr;       ///< Set only while the poll function runs.
    bool m_mutable = false;
    bool m_valid = false;
    bool m_creation = false; ///< Every event records its session clock creation time (pausable games).
    Reconciliation m_reconciliation = Reconciliation::Never;
    bool m_split = false;          ///< An event's local part is final; see `reconcile_remotely`.
    Writes m_writes = Writes::Whole; ///< Which writes the running action makes.
    bool m_global_failed = false;  ///< The running split action's global writes failed and are dropped.
    const Reads* m_judged = nullptr; ///< While the authority judges an event: the committed global values.
    std::uint64_t m_logic_calls = 0;

    /// The JS string of `text`, a name with static storage, made the first time it is needed.
    const jac::Value& interned(std::string_view text) {
        for (const auto& [known, value] : m_names) {
            if (known == text)
                return value;
        }

        m_names.emplace_back(text, jac::Value::from(m_machine.context(), text));
        return m_names.back().second;
    }

    static std::uint32_t word(double value) {
        if (!std::isfinite(value) || value < 0 || value > 0xffffffffu || std::floor(value) != value)
            throw std::runtime_error("expected u32");

        return static_cast<std::uint32_t>(value);
    }

    /// A value a field takes: a word, or a 6-byte device id. One wider than the field fails the action when written.
    static std::uint64_t id(double value) {
        if (!std::isfinite(value) || value < 0 || value > 0x1p53 || std::floor(value) != value)
            throw std::runtime_error("expected an integer");

        return static_cast<std::uint64_t>(value);
    }

    void registration(Phase phase) const {
        if (m_phase == Phase::Sealed)
            throw std::runtime_error("game registration is sealed");

        if (m_phase != phase && phase == Phase::Logic)
            throw std::runtime_error("a device adapter may register only `adapter`, `renderer` and `poller`");

        if (m_phase != phase)
            throw std::runtime_error("game logic cannot register `adapter`, `renderer` or `poller`");
    }

    /// Nine words, or ten with the scope; code built before scopes were emitted declares none, which reads as local
    /// (environment for an external field).
    static Definition read_definition(jac::Array data) {
        const auto length = data.length();

        if (length != 12)
            throw std::runtime_error("invalid field definition");

        auto at = [&](unsigned index) { return word(data.get<double>(index)); };
        const SetupField definition{
            .code = at(6),
            .bounds = {.min = at(1), .max = at(2)},
            .initializer = {.kind = static_cast<InitKind>(at(3)), .first = at(4), .last = at(5)}};
        const auto scope = at(9);

        if (at(3) > 2 || at(7) > 1 || at(8) > 1 || scope < 1 || scope > 4 || !valid_setup(std::span(&definition, 1)))
            throw std::runtime_error("invalid setup definition");

        return {.field = definition,
                .external = at(7) != 0,
                .readonly = at(8) != 0,
                .scope = static_cast<FieldScope>(scope)};
    }

    /**
     * Places `count` values of `definition` next in the class's state bytes at the width and offset its `data` ends in
     * (tet/docs/state-layout.md#packing), or none (width 0) for one kept outside the state: packed in order, each a u8,
     * u16 or u32 wide enough for its declared maximum or a 6-byte id, within the budget. Keeps the offset in
     * `definition` and returns the width: a scalar field's width is where the next begins, a component's is kept with
     * its LVar.
     */
    std::uint32_t place(jac::Array data, Definition& definition, std::uint32_t count) {
        const auto width = word(data.get<double>(10u));
        const auto offset = word(data.get<double>(11u));
        const auto max = definition.field.bounds.max;
        const auto fits = width == 6 || width == 4 || (width == 2 && max <= 0xffff) || (width == 1 && max <= 0xff);

        if (count == 0 ? width != 0 || offset != 0
                       : !fits || offset != m_state_bytes || m_state_bytes + width * count > device_limits::state_bytes)
            throw std::runtime_error("a field's width or offset does not match the class's layout");

        definition.offset = static_cast<std::uint8_t>(offset);
        m_state_bytes += width * count;
        return width;
    }

    /// Where `lvar`'s own component at slot index `slot` lies in the state.
    static Placement component_placement(const Lvar& lvar, std::uint32_t slot) {
        return {.offset = static_cast<std::uint8_t>(lvar.component + slot * lvar.width), .width = lvar.width};
    }

    /// The target and slot index of component `index`: the own components in target order, one a slot.
    std::pair<std::size_t, std::uint32_t> component_of(std::size_t index) const {
        for (std::size_t i = 0; i < m_target_count; ++i) {
            const auto& lvar = m_lvars[i];
            if (lvar.component == no_component)
                continue;

            if (index < lvar.slots)
                return {i, static_cast<std::uint32_t>(index)};

            index -= lvar.slots;
        }

        throw std::out_of_range("no such LVar component");
    }

    /// Where a game with a full root keeps the timeline event number a history holds: a u16 after the scalar fields.
    Placement timeline_placement() const {
        return {.offset = static_cast<std::uint8_t>(m_field_bytes), .width = 2};
    }

    static FieldDescription describe(const Definition& definition) {
        return {.code = definition.field.code,
                .scope = definition.scope,
                .min = definition.field.bounds.min,
                .max = definition.field.bounds.max};
    }

    /**
     * External fields take their baseline from `external`. So does the singleton's own environment field when
     * `external` has its code: the root resolved it once for the session, and every owner must start from it.
     */
    static std::uint32_t setup_value(const Definition& entry, const SetupContext& setup,
                                     std::span<const SetupEntry> external) {
        const auto& definition = entry.field;
        std::optional<std::uint32_t> baseline;

        for (const auto& candidate : external) {
            if (candidate.key != definition.code)
                continue;

            if (baseline || !detail::within_setup_bounds(candidate.value, definition.bounds))
                throw std::runtime_error("duplicate or invalid external setup baseline");

            baseline = candidate.value;
        }

        if (entry.external && !baseline)
            throw std::runtime_error("missing external setup baseline");

        if (baseline)
            return *baseline;

        std::uint32_t result;
        if (!resolve_setup(std::span(&definition, 1), setup, std::span(&result, 1)))
            throw std::runtime_error("missing or invalid setup row");

        return result;
    }

    void install(jac::Module& module) {
        jac::FunctionFactory ff(m_machine.context());
        // Logic for the partial-root runtime passes ABI 2 third; Bayou logic passes nothing, which reads as ABI 1.
        module.addExport("configure", ff.newFunction([this](bool owner, double code, jac::Value abi) {
            registration(Phase::Logic);
            if (m_configured)
                throw std::runtime_error("duplicate configuration");

            m_class_id = word(code);
            if (m_class_id == 0)
                throw std::runtime_error("invalid class code");

            m_abi = abi.isUndefined() ? bayou_abi : word(abi.to<double>());
            if (m_abi != bayou_abi && m_abi != partial_abi)
                throw std::runtime_error("unsupported logic ABI");

            m_configured = true;
            m_owner_scoped = owner;
        }));
        module.addExport("field", ff.newFunction([this](jac::Array data) {
            registration(Phase::Logic);
            const auto index = word(data.get<double>(0u));
            if (index != m_field_count || index >= Fields || m_component_count || m_layout_count)
                throw std::runtime_error("field capacity or ordering");

            m_fields[index] = read_definition(data);
            place(data, m_fields[index], 1);
            m_field_bytes = m_state_bytes;
            ++m_field_count;
        }));
        // Bayou: target(definition, kind), a flag (0) or counter (2) in the stable ledger. Partial-root runtime:
        // target(definition, kind, first, slots, own) with the LvarKind codes; a KeyedCounter has `slots` slots from
        // key value `first`, and `own` gives this class component words in its state, after the scalar fields.
        module.addExport("target", ff.newFunction([this](jac::Array data, double raw_kind, jac::Value first,
                                                         jac::Value slots, jac::Value own) {
            registration(Phase::Logic);
            const auto index = word(data.get<double>(0u));
            const auto kind = word(raw_kind);
            const auto partial = m_abi == partial_abi;
            if (index != m_target_count || index >= Targets || (!partial && kind != 0 && kind != 2) ||
                kind > static_cast<std::uint32_t>(LvarKind::Keyed) || partial == first.isUndefined())
                throw std::runtime_error("target capacity or kind");

            m_target_definitions[index] = read_definition(data);
            if (kind == 0 && m_target_definitions[index].field.bounds.max > 1)
                throw std::runtime_error("invalid flag baseline");

            // Only a partial-root class's own components are in its state: a Flag one byte, a Max by its range, a
            // counter's component a u32, a KeyedCounter's one a slot.
            const auto in_state = partial && own.to<bool>();
            const auto width = place(data, m_target_definitions[index], in_state ? word(slots.to<double>()) : 0);
            if (in_state && (kind == 0 ? width != 1 : kind != 1 && width != 4))
                throw std::runtime_error("a monotonic field's width does not match its kind");

            if (partial)
                m_lvars[index] = lvar(static_cast<LvarKind>(kind), word(first.to<double>()), word(slots.to<double>()),
                                      own.to<bool>(), m_target_definitions[index], width);
            else
                m_targets[index] = static_cast<Lattice>(kind);

            ++m_target_count;
        }));
        module.addExport("event", ff.newFunction([this](double code, bool reject, double auth, double target,
                                                        double value, double threshold, double minimum) {
            registration(Phase::Logic);
            const auto authorization = word(auth);
            const auto destination = word(target);
            const auto dependency = word(threshold);
            // Events come first; a partial-root runtime class's rules and reactions follow them.
            if (word(code) != m_entry_count + 1 || m_entry_count != m_event_count || m_entry_count == Events ||
                authorization > 2 ||
                (authorization == 0 && (destination != no_target || word(value) != 0 || dependency != no_target)) ||
                (authorization != 0 && (destination >= m_target_count || m_abi == partial_abi)) ||
                (dependency != no_target && dependency >= m_target_count) ||
                (authorization == 1 && dependency != no_target) || (authorization == 2 && dependency == no_target))
                throw std::runtime_error("invalid event descriptor");

            m_events[m_entry_count++] = {.stable = {.authorization = static_cast<Authorization>(authorization),
                                                    .target = static_cast<Target>(destination),
                                                    .value = word(value),
                                                    .threshold = static_cast<Target>(dependency),
                                                    .threshold_value = word(minimum)},
                                         .capture_begin = static_cast<std::uint16_t>(m_capture_count),
                                         .reject_on_submit = reject};
            ++m_event_count;
        }));
        // Partial-root runtime: the next entry is the root class's rule for request `type`; captures are its data.
        module.addExport("rule", ff.newFunction([this](double code, double type) {
            registration(Phase::Logic);
            add_entry(word(code), Entry::Request, word(type));
        }));
        // Partial-root runtime: the next entry is this class's reaction to timeline event `type`; captures are its
        // data.
        module.addExport("on", ff.newFunction([this](double code, double type) {
            registration(Phase::Logic);
            add_entry(word(code), Entry::Reaction, word(type));
        }));
        // Game with a full root: the last event is this class's reaction to timeline event `type`, an operation of its
        // history whose first recorded word is the timeline event number and whose others are the timeline event's
        // data.
        module.addExport("reaction", ff.newFunction([this](double event, double type) {
            registration(Phase::Logic);
            const auto code = word(type);
            if (m_abi != bayou_abi || word(event) != m_entry_count || m_entry_count == 0 || code == 0 || code > 0xff ||
                find(Entry::Reaction, code) || m_state_bytes + 2 > device_limits::state_bytes)
                throw std::runtime_error("invalid reaction descriptor");

            auto& operation = m_events[m_entry_count - 1];
            const auto first = captures(operation);
            if (operation.entry != Entry::Event || operation.stable.authorization != Authorization::None ||
                operation.due_field != no_due_field || first.empty() || first[0].payload_word != 1 ||
                first[0].count != 1 || first[0].min == 0)
                throw std::runtime_error("invalid reaction descriptor");

            operation.entry = Entry::Reaction;
            operation.type = static_cast<std::uint8_t>(code);
        }));
        module.addExport("captureDefinition", ff.newFunction([this](double event, double code, double min, double max,
                                                                    double count, double offset) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0 || m_capture_count == Captures)
                throw std::runtime_error("capture capacity or ordering");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.timed)
                throw std::runtime_error("captures must be defined before the recorded time");

            if (operation.observed)
                throw std::runtime_error("captures must be defined before the recorded reads");

            const RandomCapture capture{.code = word(code),
                                        .min = word(min),
                                        .max = word(max),
                                        .count = word(count),
                                        .payload_word = word(offset)};
            define_capture(capture);
        }));
        // A capture of the last event that its device records after the inputs of the `adapter` export, in word
        // order, one word or a binding's two (a 6-byte id): observe(event, code, min, max, kind, field code, slot field
        // + 1 or 0, literal slot).
        module.addExport("observe", ff.newFunction([this](double event, double code, double min, double max,
                                                          double kind, double field, double slot_field, double slot) {
            registration(Phase::Logic);
            const auto observation = word(kind);
            // A reaction and a responder's rule record the physical values they read after their data; every other
            // read is an event's.
            const auto typed_entry = m_entry_count != 0 ? m_events[m_entry_count - 1].entry : Entry::Event;
            const auto reaction = (typed_entry == Entry::Reaction || typed_entry == Entry::Respond) &&
                                  observation == static_cast<std::uint32_t>(Observation::Physical);
            if (word(event) != m_entry_count ||
                (m_entry_count != m_event_count && !reaction) || m_entry_count == 0 ||
                m_observation_count == Captures || m_events[m_entry_count - 1].timed)
                throw std::runtime_error("recorded read ordering");

            const auto index = word(slot_field);
            auto& operation = m_events[m_entry_count - 1];

            if (observation < static_cast<std::uint32_t>(Observation::Environment) ||
                observation > static_cast<std::uint32_t>(Observation::Global) || index > m_field_count ||
                // Global values only under a full root, LVars only under a partial one.
                (observation == static_cast<std::uint32_t>(Observation::Global) && m_abi != bayou_abi) ||
                (observation == static_cast<std::uint32_t>(Observation::Environment) && m_abi == bayou_abi) ||
                !valid_read(operation, static_cast<Observation>(observation), word(min), word(max), word(field),
                            word(slot)))
                throw std::runtime_error("invalid recorded read descriptor");

            const auto count = observation == static_cast<std::uint32_t>(Observation::Neighbor) ? 2u : 1u;
            define_capture({.code = word(code),
                            .min = word(min),
                            .max = word(max),
                            .count = count,
                            .payload_word = static_cast<std::uint32_t>(operation.input_words + 1u)});
            m_observations[m_observation_count++] = {.capture = static_cast<std::uint16_t>(m_capture_count - 1),
                                                     .kind = static_cast<Observation>(observation),
                                                     .slot_field = static_cast<std::uint8_t>(index),
                                                     .where_begin = static_cast<std::uint16_t>(m_condition_count),
                                                     .code = word(field),
                                                     .slot = word(slot)};
            operation.observed += count;
        }));
        // A test of the last event's binding, the read registered last, on the bound neighbor's advertised value of
        // field `field`: where(event, field code, min, max).
        module.addExport("where", ff.newFunction([this](double event, double field, double min, double max) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_observation_count == 0 ||
                m_condition_count == Captures || word(min) > word(max))
                throw std::runtime_error("invalid binding test");

            auto& binding = m_observations[m_observation_count - 1];
            if (binding.kind != Observation::Neighbor || binding.capture < m_events[m_entry_count - 1].capture_begin ||
                binding.where_count == 0xff)
                throw std::runtime_error("invalid binding test");

            m_conditions[m_condition_count++] = {.code = word(field), .min = word(min), .max = word(max)};
            ++binding.where_count;
        }));
        // The last event is made when a neighbor enters (1) or leaves (2) its first binding, never by the device
        // adapter: encounter(event, kind).
        module.addExport("encounter", ff.newFunction([this](double event, double kind) {
            registration(Phase::Logic);
            const auto which = word(kind);
            if (word(event) != m_entry_count || m_entry_count != m_event_count || m_entry_count == 0 || which < 1 ||
                which > 2)
                throw std::runtime_error("invalid encounter descriptor");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.encounter != Encounter::None || operation.due_field != no_due_field ||
                operation.input_words != operation.observed || !first_binding(operation))
                throw std::runtime_error("invalid encounter descriptor");

            operation.encounter = static_cast<Encounter>(which);
        }));
        // The class's physical field `index`, in index order before its events, with its range.
        module.addExport("physical", ff.newFunction([this](double index, double min, double max) {
            registration(Phase::Logic);
            if (word(index) != m_physical_count || m_physical_count == Fields ||
                m_entry_count != 0 || word(min) > word(max))
                throw std::runtime_error("invalid physical field descriptor");

            m_physical[m_physical_count++] = {.min = word(min), .max = word(max)};
        }));
        // The last event is a tick, made by the runtime every `period` ms of game time, never by the device adapter; a
        // merged run of it (partial root only) spans at most `maxMerge` ms: tick(event, period, maxMerge).
        module.addExport("tick", ff.newFunction([this](double event, double period, double max_merge) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count != m_event_count ||
                m_entry_count == 0 || word(period) < 1000 || word(max_merge) < word(period))
                throw std::runtime_error("invalid tick descriptor");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.period != 0 || operation.encounter != Encounter::None || operation.due_field != no_due_field ||
                operation.input_words != operation.observed)
                throw std::runtime_error("invalid tick descriptor");

            operation.period = word(period);
            operation.max_merge = word(max_merge);
        }));
        // The verifier allows the last event's consecutive firings to be merged into one record or operation (stable
        // and commuting against other devices' operations, no outward effect): mergeable(event).
        module.addExport("mergeable", ff.newFunction([this](double event) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count != m_event_count || m_entry_count == 0)
                throw std::runtime_error("invalid mergeable descriptor");

            m_events[m_entry_count - 1].mergeable = true;
        }));
        // Partial-root runtime: this class takes side `role` (1 initiator, 2 responder) of transaction `type`, which
        // ends in `mode` (0 loss, 1 doubling) when its sides part, waits `giveUpAfter` ms and has the other side in
        // class `counterpart`: transaction(type, role, mode, giveUpAfter, counterpart). Before the class's events.
        module.addExport("transaction", ff.newFunction([this](double type, double role, double mode,
                                                              double give_up, double counterpart) {
            registration(Phase::Logic);
            const auto code = word(type);
            const auto side = word(role);
            if (m_abi != partial_abi || m_entry_count != 0 || m_transaction_count == m_transactions.size() ||
                code == 0 || code > 0xff || side < 1 || side > 2 || word(mode) > 1 || word(give_up) == 0 ||
                word(counterpart) > 0xff || transaction(code, static_cast<TransactionRole>(side)))
                throw std::runtime_error("invalid transaction descriptor");

            m_transactions[m_transaction_count++] = {.type = static_cast<std::uint8_t>(code),
                                                     .role = static_cast<TransactionRole>(side),
                                                     .mode = static_cast<TransactionMode>(word(mode)),
                                                     .give_up_ms = word(give_up),
                                                     .counterpart_class = word(counterpart)};
        }));
        // Partial-root runtime: the next leg of the transaction side registered last, on this side's scalar field
        // `field`, which gives `amount` units (gives 1) or receives them (0): leg(type, role, field, amount, gives).
        module.addExport("leg", ff.newFunction([this](double type, double role, double field, double amount,
                                                      double gives) {
            registration(Phase::Logic);
            auto* side = last_transaction(word(type), word(role));
            const auto index = word(field);
            if (!side || side->leg_count == side->legs.size() || index >= m_field_count || m_fields[index].readonly ||
                word(amount) == 0 || word(gives) > 1)
                throw std::runtime_error("invalid transaction leg");

            side->legs[side->leg_count++] = {
                .field = static_cast<std::uint8_t>(index), .amount = word(amount), .gives = word(gives) == 1};
        }));
        // Partial-root runtime: the next data word of the transaction side registered last, in capture-name order:
        // transactionData(type, role, min, max, count), one word at a time.
        module.addExport("transactionData", ff.newFunction([this](double type, double role, double min, double max,
                                                                  double count) {
            registration(Phase::Logic);
            auto* side = last_transaction(word(type), word(role));
            if (!side || side->leg_count == 0 || side->data_count == side->data.size() || word(count) != 1 ||
                word(min) > word(max))
                throw std::runtime_error("invalid transaction data");

            side->data[side->data_count++] = {.min = word(min), .max = word(max)};
        }));
        // Partial-root runtime: the next entry is the responder's rule for transaction `type`, or the initiator's
        // action when it settled or failed; captures are its data, a rule's physical reads after them.
        module.addExport("respond", ff.newFunction([this](double code, double type) {
            registration(Phase::Logic);
            transaction_entry(word(code), Entry::Respond, word(type), TransactionRole::Responder);
        }));
        module.addExport("settled", ff.newFunction([this](double code, double type) {
            registration(Phase::Logic);
            transaction_entry(word(code), Entry::Settled, word(type), TransactionRole::Initiator);
        }));
        module.addExport("failed", ff.newFunction([this](double code, double type) {
            registration(Phase::Logic);
            transaction_entry(word(code), Entry::Failed, word(type), TransactionRole::Initiator);
        }));
        // One data element group of a request this class sends (kind 0) or of a timeline event of the package (kind 1),
        // in capture-name order: message(kind, type, min, max, count). A device class of a game with a full root sends
        // no requests and keeps a hidden u16 after its scalar fields for its timeline events: the timeline event number
        // its history holds.
        module.addExport("message", ff.newFunction([this](double kind, double type, double min, double max,
                                                          double count) {
            registration(Phase::Logic);
            const auto entry = word(kind) == 0 ? Entry::Request : Entry::Reaction;
            const auto code = word(type);
            const auto words = word(count);
            const auto bayou = m_abi == bayou_abi;
            if (word(kind) > 1 || (bayou && entry == Entry::Request) || m_layout_count == Captures || code == 0 ||
                code > 0xff || word(min) > word(max) || words > record_words ||
                message_words(entry, code).value_or(0) + words > record_words ||
                (bayou && m_state_bytes + 2 > device_limits::state_bytes))
                throw std::runtime_error("invalid message layout");

            m_layouts[m_layout_count++] = {.entry = entry,
                                           .type = static_cast<std::uint8_t>(code),
                                           .count = static_cast<std::uint16_t>(words),
                                           .min = word(min),
                                           .max = word(max)};
        }));
        // The time word follows the recorded inputs, so an event defines it after its captures.
        module.addExport("recordTime", ff.newFunction([this](double event) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0)
                throw std::runtime_error("recorded time ordering");

            auto& operation = m_events[m_entry_count - 1];
            const auto capacity = m_abi == partial_abi ? record_words + 1 : Words;
            if (operation.timed || operation.stable.authorization != Authorization::None ||
                operation.input_words + 2u > capacity || operation.entry == Entry::Request)
                throw std::runtime_error("invalid recorded time descriptor");

            operation.timed = true;
        }));
        // A scheduled event's device submits it once the game time reaches the time in its due field.
        module.addExport("schedule", ff.newFunction([this](double event, double code) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0)
                throw std::runtime_error("schedule ordering");

            auto& operation = m_events[m_entry_count - 1];
            const auto field = word(code);
            if (!operation.timed || operation.input_words != operation.observed ||
                operation.due_field != no_due_field || operation.encounter != Encounter::None ||
                operation.entry != Entry::Event || field >= m_field_count || m_fields[field].readonly ||
                m_fields[field].field.bounds.min != 0 || m_fields[field].field.bounds.max != 0xffffffffu)
                throw std::runtime_error("invalid schedule descriptor");

            operation.due_field = static_cast<std::uint16_t>(field);
        }));
        module.addExport("install", ff.newFunction([this](jac::Function handler) {
            registration(Phase::Logic);
            if (m_handler)
                throw std::runtime_error("duplicate game handler");

            m_handler = std::move(handler);
        }));
        module.addExport("adapter", ff.newFunction([this](jac::Function adapter) {
            registration(Phase::Adapter);
            if (m_adapter)
                throw std::runtime_error("duplicate event translation function");

            m_adapter = std::move(adapter);
        }));
        module.addExport("renderer", ff.newFunction([this](jac::Function renderer) {
            registration(Phase::Adapter);
            if (m_renderer)
                throw std::runtime_error("duplicate renderer");

            m_renderer = std::move(renderer);
        }));
        module.addExport("poller", ff.newFunction([this](jac::Function poller) {
            registration(Phase::Adapter);
            if (m_poller || m_physical_count == 0)
                throw std::runtime_error("a duplicate poll function, or one for a class without physical state");

            m_poller = std::move(poller);
        }));
        // The poll function reads the hardware, and only it: undefined for a reading the hardware does not have.
        module.addExport("sense", ff.newFunction([this](std::string name) {
            if (!m_sensors)
                throw std::runtime_error("hardware readings outside the poll function");

            const auto value = m_sensors->reading(name);
            return value ? jac::Value::from(m_machine.context(), static_cast<double>(*value))
                         : jac::Value::undefined(m_machine.context());
        }));
        // An operand reads the state before the event (atomic events): writes apply in order, reads never see them.
        module.addExport("read", ff.newFunction([this](double code) { return static_cast<double>(operand(word(code))); }));
        module.addExport("capture", ff.newFunction([this](double code, double element) {
            return static_cast<double>(capture(word(code), word(element)));
        }));
        // A recorded device id: two words of a capture, its low 32 bits, then its high 16.
        module.addExport("captureId", ff.newFunction([this](double code) {
            return static_cast<double>(capture(word(code), 0) | DeviceId{capture(word(code), 1)} << 32);
        }));
        // Rules read only the time their event recorded, never a live clock, so replay cannot flip.
        module.addExport("eventTime", ff.newFunction([this] { return static_cast<double>(event_time()); }));
        // Device ids that are not recorded (tet/docs/state-layout.md#device-ids-as-values): the device's own, and in a
        // transaction's rules the other side's; 6-byte ids, exact in a double.
        module.addExport("self", ff.newFunction([this] { return static_cast<double>(m_context.owner_identity); }));
        module.addExport("counterpart",
                         ff.newFunction([this] { return static_cast<double>(m_context.counterpart); }));
        // Device adapters, input and renderer, read the device's game time, as part of their read-only snapshot.
        module.addExport("gameTime", ff.newFunction([this] {
            if (!m_game_time)
                throw std::runtime_error("game time outside a device adapter");

            return static_cast<double>(*m_game_time);
        }));
        module.addExport("set", ff.newFunction([this](double code, double value) { set(word(code), id(value)); }));
        module.addExport("add", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            if (amount > 0xffffffffu - old) {
                fail(index);
                return;
            }

            set(index, old + amount);
        }));
        module.addExport("subtract", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            if (amount > old || old - amount < outgoing(index)) {
                fail(index);
                return;
            }

            set(index, old - amount);
        }));
        // Stops at the declared minimum plus the units reserved to give, which the field always holds.
        module.addExport("subtractClamped", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            const auto min = m_fields[index].field.bounds.min + outgoing(index);
            set(index, old <= min || amount >= old - min ? min : old - amount);
        }));
        // Stops at the declared maximum less the room reserved for units to come, which the field always keeps.
        module.addExport("addClamped", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            const auto max = m_fields[index].field.bounds.max - incoming(index);
            set(index, old >= max || amount >= max - old ? max : old + amount);
        }));
        // Partial-root runtime: add to this class's own component of LVar `target` at `slot` (raise a flag, join a
        // max).
        module.addExport("contribute", ff.newFunction([this](double target, double slot, double value) {
            contribute(word(target), word(slot), word(value));
        }));
        // Partial-root runtime: the value of LVar `target` at `slot`, for a threshold guard or a root rule's read.
        module.addExport("lvar", ff.newFunction([this](double target, double slot) {
            return static_cast<double>(lvar_value(word(target), word(slot)));
        }));
        // Partial-root runtime: a device's action sends request `type`; the root's emits timeline event `type`.
        module.addExport("request", ff.newFunction([this](double type, jac::Array data) {
            emit(Entry::Request, word(type), data);
        }));
        module.addExport("pushTimelineEvent", ff.newFunction([this](double type, jac::Array data) {
            emit(Entry::Reaction, word(type), data);
        }));
        // Partial-root runtime: a device's event starts transaction `type` with the neighbor `owner` it bound.
        module.addExport("start", ff.newFunction([this](double type, double owner, jac::Array data) {
            start(word(type), id(owner), data);
        }));
    }

    /// The transaction side registered last, if it is side `role` of `type`.
    TransactionSide* last_transaction(std::uint32_t type, std::uint32_t role) {
        if (m_entry_count != 0 || m_transaction_count == 0)
            return nullptr;

        auto& side = m_transactions[m_transaction_count - 1];
        return side.type == type && static_cast<std::uint32_t>(side.role) == role ? &side : nullptr;
    }

    /// The next entry after the events, rules and reactions: one of side `role` of transaction `type`, once.
    void transaction_entry(std::uint32_t code, Entry entry, std::uint32_t type, TransactionRole role) {
        if (!transaction(type, role))
            throw std::runtime_error("an entry of a transaction side this class does not take");

        add_entry(code, entry, type);
    }

    /// A transaction the running event starts, its data checked against the side's ranges.
    void start(std::uint32_t type, DeviceId owner, jac::Array data) {
        if (!m_mutable || !m_effects || m_events[m_entry].entry != Entry::Event)
            throw std::runtime_error("a transaction starts only in a partial-root runtime event's action");

        const auto* side = transaction(type, TransactionRole::Initiator);

        if (!side || data.length() != side->data_count)
            throw std::runtime_error("undeclared transaction or wrong data length");

        std::array<std::uint32_t, device_limits::transaction_data_words> words{};

        for (std::uint32_t i = 0; i < side->data_count; ++i) {
            words[i] = word(data.get<double>(i));
            m_valid = m_valid && words[i] >= side->data[i].min && words[i] <= side->data[i].max;
        }

        if (m_valid)
            m_effects->start(type, owner, std::span(words).first(side->data_count), event_time());
    }

    /// A partial-root runtime LVar descriptor; `own` keeps this class's components, `width` bytes a slot, in its state
    /// at the offset `place` gave `definition`.
    Lvar lvar(LvarKind kind, std::uint32_t first, std::uint32_t slots, bool own, const Definition& definition,
              std::uint32_t width) {
        const auto keyed = kind == LvarKind::Keyed;

        // A local monotonic field has one writer, this class, so it is its own only component.
        if (slots == 0 || slots > (keyed ? device_limits::keyed_slots : 1u) || (!keyed && first != 0) ||
            first > 0xffffffffu - (slots - 1) || (!definition.external && (keyed || !own)))
            throw std::runtime_error("invalid LVar descriptor");

        Lvar out{.kind = kind, .first = first, .slots = static_cast<std::uint16_t>(slots)};

        // Records and frames index a class's values, its scalar fields and then its components, as words.
        if (own) {
            if (m_field_count + m_component_count + slots > Fields)
                throw std::runtime_error("class value capacity exceeded by LVar components");

            out.width = static_cast<std::uint8_t>(width);
            out.component = definition.offset;
            m_component_count += slots;
        }

        return out;
    }

    /// The next entry after the events: a request rule or a reaction, one per type.
    void add_entry(std::uint32_t code, Entry entry, std::uint32_t type) {
        if (m_abi != partial_abi || code != m_entry_count + 1 || m_entry_count == Events || type == 0 || type > 0xff ||
            find(entry, type))
            throw std::runtime_error("invalid rule or reaction descriptor");

        m_events[m_entry_count++] = {.capture_begin = static_cast<std::uint16_t>(m_capture_count),
                                     .reject_on_submit = true,
                                     .entry = entry,
                                     .type = static_cast<std::uint8_t>(type)};
    }

    /// Add a capture to the last entry; a recorded one takes the words right after the entry's previous ones.
    void define_capture(const RandomCapture& capture) {
        auto& operation = m_events[m_entry_count - 1];
        // Bayou payloads hold the code and its inputs in `Words`; a partial-root runtime record holds `record_words`
        // after it.
        const auto partial = m_abi == partial_abi;
        const std::size_t capacity = partial ? record_words + 1 : Words;
        const std::size_t elements = partial && capture.payload_word ? record_words : 64;
        const auto random = capture.payload_word == 0;

        if (m_capture_count == Captures || capture.code == 0 || capture.count == 0 || capture.count > elements ||
            capture.min > capture.max || (random && operation.entry != Entry::Event) ||
            (!random && (capture.payload_word != operation.input_words + 1u || capture.count >= capacity ||
                         capture.payload_word > capacity - capture.count ||
                         operation.stable.authorization != Authorization::None)))
            throw std::runtime_error("invalid capture descriptor");

        for (const auto& previous : captures(operation)) {
            if (previous.code == capture.code)
                throw std::runtime_error("duplicate capture code");
        }

        m_captures[m_capture_count++] = capture;
        ++operation.capture_count;

        if (!random)
            operation.input_words += capture.count;
    }

    /// Data words of request (`Entry::Request`) or timeline event (`Entry::Reaction`) `type` as this class registered
    /// it, or nothing if it registered no layout for it.
    std::optional<std::size_t> message_words(Entry entry, std::uint32_t type) const {
        std::optional<std::size_t> words;

        for (std::size_t i = 0; i < m_layout_count; ++i) {
            if (m_layouts[i].entry == entry && m_layouts[i].type == type)
                words = words.value_or(0) + m_layouts[i].count;
        }

        return words;
    }

    /// Whether this full-game class knows timeline events, so that its state keeps the hidden timeline event word.
    bool has_timeline_events() const {
        return m_abi == bayou_abi && std::any_of(m_layouts.begin(), m_layouts.begin() + m_layout_count,
                                                 [](const Layout& layout) { return layout.entry == Entry::Reaction; });
    }

    /// Whether a `TimelineEventMark` payload names a timeline event this class knows, a number, and nothing else.
    bool valid_timeline_event(const Payload& payload) const {
        if (!message_words(Entry::Reaction, payload[0] & ~TimelineEventMark::marker) || payload[1] == 0)
            return false;

        return std::all_of(payload.begin() + 2, payload.end(), [](std::uint32_t word) { return word == 0; });
    }

    /// The entry index a call runs: an event by its code, or a rule or reaction by its type.
    std::optional<std::size_t> find(Entry entry, std::uint32_t code) const {
        if (entry == Entry::Event)
            return code == 0 || code > m_event_count ? std::nullopt : std::optional<std::size_t>(code - 1);

        // In a game with a full root, reactions are events; a partial-root runtime class's rules and reactions follow
        // its events.
        for (std::size_t i = 0; i < m_entry_count; ++i) {
            if (m_events[i].entry == entry && m_events[i].type == code)
                return i;
        }

        return std::nullopt;
    }

    std::span<const RandomCapture> captures(const Event& event) const {
        return std::span(m_captures).subspan(event.capture_begin, event.capture_count);
    }

    /// Words the event translation function supplies for an event: its recorded inputs other than the device's reads.
    static std::size_t adapter_words(const Event& event) {
        return event.input_words - event.observed;
    }

    /// Whether `words` are an entry's recorded words: its inputs in their ranges, then the time word if timed.
    bool valid_words(const Event& event, std::span<const std::uint32_t> words) const {
        if (words.size() != event.input_words + std::size_t{event.timed})
            return false;

        return valid_inputs(event, words);
    }

    /// Whether the recorded inputs at the front of `words` are in their declared ranges.
    bool valid_inputs(const Event& event, std::span<const std::uint32_t> words) const {
        for (const auto& descriptor : captures(event)) {
            for (std::size_t i = 0; descriptor.payload_word && i < descriptor.count; ++i) {
                const auto value = words[descriptor.payload_word - 1 + i];
                if (value < descriptor.min || value > descriptor.max)
                    return false;
            }
        }

        return true;
    }

    /**
     * Complete event `code`'s record in `out`, whose front holds the event translation function's words: the device's
     * reads after them, then its game time if timed. Nothing if a word is out of its range.
     */
    std::optional<Call> complete(std::uint32_t code, const State& state, std::uint32_t game_time, const Reads& reads,
                                 RecordWords out) const {
        const auto& event = m_events[code - 1];

        // In registration order: a binding before the values it reads, a read before the time it was heard.
        for (std::size_t i = 0; i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture < event.capture_begin ||
                observation.capture >= event.capture_begin + event.capture_count)
                continue;

            record(event, observation, state, game_time, reads, out);
        }

        if (event.timed)
            out[event.input_words] = game_time;

        const auto words = out.first(event.input_words + std::size_t{event.timed});
        if (!valid_inputs(event, words))
            return std::nullopt;

        return Call{.entry = Entry::Event, .code = code, .words = words};
    }

    /**
     * Bayou event `code`, made by the device rather than its event translation function: its reads from `reads` and
     * its game time, if timed. Nothing if a word is out of its range, or the event reads and there is no `reads`.
     */
    std::optional<Payload> made(std::uint32_t code, const State& state, std::uint32_t game_time,
                                const Reads* reads) const {
        const auto& event = m_events[code - 1];
        Payload payload{code};

        if (event.observed && !reads)
            return std::nullopt;

        record_reads(event, payload, state, game_time, reads);

        payload = record_time(payload, game_time);
        return valid_payload(payload) ? std::optional(payload) : std::nullopt;
    }

    /// A Bayou event's reads, written after its inputs from `reads`; whether it has any. Without `reads` an
    /// event that reads nothing is still made, and one that reads is refused.
    bool record_reads(const Event& event, Payload& payload, const State& state, std::uint32_t game_time,
                      const Reads* reads) const {
        if (!event.observed)
            return false;

        if (!reads)
            throw std::runtime_error("an event that reads needs what this device heard");

        std::array<std::uint32_t, record_words> words{};
        std::copy(payload.begin() + 1, payload.end(), words.begin());

        for (std::size_t i = 0; i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture < event.capture_begin ||
                observation.capture >= event.capture_begin + event.capture_count)
                continue;

            const auto& descriptor = m_captures[observation.capture];
            record(event, observation, state, game_time, *reads, RecordWords(words));
            std::copy_n(words.begin() + descriptor.payload_word - 1, descriptor.count,
                        payload.begin() + descriptor.payload_word);
        }

        return true;
    }

    /// Records one read of `event` in `out` as its device creates it: a binding's 6-byte id as two words, its low 32
    /// bits then its high 16, any other read as one; `out` holds the words recorded before it.
    void record(const Event& event, const Read& observation, const State& state, std::uint32_t game_time,
                const Reads& reads, RecordWords out) const {
        const auto at = m_captures[observation.capture].payload_word - 1;

        if (observation.kind != Observation::Neighbor) {
            out[at] = recorded(event, observation, state, game_time, reads, out);
            return;
        }

        const auto id = reads.neighbor(query(observation));
        out[at] = static_cast<std::uint32_t>(id);
        out[at + 1] = static_cast<std::uint32_t>(id >> 32);
    }

    /// The word a device records for one read of `event` other than a binding; `out` holds the words recorded before
    /// it.
    std::uint32_t recorded(const Event& event, const Read& observation, const State& state, std::uint32_t game_time,
                           const Reads& reads, RecordWords out) const {
        const auto& descriptor = m_captures[observation.capture];

        switch (observation.kind) {
        case Observation::Environment:
            return reads.lvar(observation.code,
                              observation.slot_field ? value(state, observation.slot_field - 1u) : observation.slot);
        case Observation::NeighborhoodMax:
        case Observation::NeighborhoodSum:
            return reads.neighborhood(observation.kind, observation.code);
        case Observation::Neighbor:
            break; // Two words, which `record` writes.
        case Observation::NeighborValue: {
            const auto owner = id_of(event, observation.slot, out);
            return owner ? reads.neighbor_value(owner, observation.code, descriptor.min) : descriptor.min;
        }
        case Observation::Physical:
            return reads.physical(observation.code);
        case Observation::Global:
            return reads.global(observation.code).value_or(descriptor.min);
        case Observation::Heard:
            break;
        }

        // When the value of another read was heard: a binding's neighbor, or the one heard longest ago of those an
        // aggregate covers. With nobody, and never later than, the event's own game time.
        const auto& timed = *read_of(event, observation.slot);
        const auto bound = timed.kind == Observation::Neighbor ? id_of(event, observation.slot, out) : DeviceId{0};

        // A global value carries its owner's game time at publishing; one never heard is as old as the game.
        if (timed.kind == Observation::Global)
            return std::min(reads.heard(Observation::Global, timed.code).value_or(0), game_time);

        const auto heard = timed.kind == Observation::Neighbor ? (bound ? reads.heard(bound) : std::nullopt)
                                                               : reads.heard(timed.kind, timed.code);
        return std::min(heard.value_or(game_time), game_time);
    }

    /// The read of `event` whose capture has code `capture`, if any.
    const Read* read_of(const Event& event, std::uint32_t capture) const {
        for (std::size_t i = 0; i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture >= event.capture_begin &&
                observation.capture < event.capture_begin + event.capture_count &&
                m_captures[observation.capture].code == capture)
                return &observation;
        }

        return nullptr;
    }

    /// The recorded word of `event`'s capture with code `capture` (one-based), which a valid read names.
    std::uint32_t word_of(const Event& event, std::uint32_t capture) const {
        return m_captures[read_of(event, capture)->capture].payload_word;
    }

    /// The 6-byte id that `event`'s binding with capture code `capture` recorded in `out`: its low word, then its high.
    DeviceId id_of(const Event& event, std::uint32_t capture, RecordWords out) const {
        const auto at = word_of(event, capture) - 1;
        return out[at] | DeviceId{out[at + 1]} << 32;
    }

    /// The first neighbor binding of `event`, if it has one.
    const Read* first_binding(const Event& event) const {
        for (std::size_t i = 0; i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.kind == Observation::Neighbor && observation.capture >= event.capture_begin &&
                observation.capture < event.capture_begin + event.capture_count)
                return &observation;
        }

        return nullptr;
    }

    NeighborQuery query(const Read& binding) const {
        return {.binding = binding.capture,
                .class_index = binding.code,
                .range = static_cast<std::uint8_t>(binding.slot),
                .where = std::span(m_conditions).subspan(binding.where_begin, binding.where_count)};
    }

    /**
     * Whether a read of `kind` with capture range `min` through `max`, `field` and `slot` may be the next of
     * `operation`: a binding has a range of at most far and reads 0 when none is bound (an `onEnter` or `onLeave`
     * binding, always bound, may say at least 1); a bound value names an earlier binding of the event, and a heard time
     * an earlier binding or aggregate; a physical value names a physical field and has its range.
     */
    bool valid_read(const Event& operation, Observation kind, std::uint32_t min, std::uint32_t max, std::uint32_t field,
                    std::uint32_t slot) const {
        switch (kind) {
        case Observation::Physical:
            return field < m_physical_count && m_physical[field].min == min && m_physical[field].max == max;
        case Observation::Neighbor:
            return slot <= 2 && min <= 1;
        case Observation::NeighborValue: {
            const auto* binding = read_of(operation, slot);
            return binding && binding->kind == Observation::Neighbor;
        }
        case Observation::Heard: {
            const auto* timed = read_of(operation, slot);
            return timed && (timed->kind == Observation::Neighbor || timed->kind == Observation::NeighborhoodMax ||
                             timed->kind == Observation::NeighborhoodSum || timed->kind == Observation::Global);
        }
        default:
            return true;
        }
    }

    /// Whether a Bayou payload is a valid event; a partial-root runtime class has none, its records being larger.
    bool valid_payload(const Payload& payload) const {
        if (m_abi != bayou_abi || payload[0] == 0 || payload[0] > m_event_count)
            return false;

        const auto& event = m_events[payload[0] - 1];
        if (!valid_inputs(event, std::span(payload).subspan(1)))
            return false;

        for (std::size_t i = event.input_words + 1u + event.timed + creates(event); i < Words; ++i) {
            if (payload[i] != 0)
                return false;
        }

        return true;
    }

    /**
     * Visits one period's firings of a merged run in order, each as a tick's payload without a creation time; false,
     * stopping, at a word that is no such firing. A valid run has at least one firing and zeros after the last.
     */
    template <class Visit> bool each_period_firing(const Payload& run, Visit&& visit) const {
        if (!RunMark::marks(run[0]) || (run[0] & 0x1fff'0000) || (run[0] & 0xffff) < 2 || run[1] == 0 ||
            (!m_creation && run[2] != 0))
            return false;

        std::size_t at = RunMark::header;
        std::size_t count = 0;

        while (at < Words && run[at] != 0) {
            const auto code = run[at];

            if (code > m_event_count || m_events[code - 1].period != run[1] || m_events[code - 1].timed ||
                m_events[code - 1].entry != Entry::Event)
                return false;

            const auto words = std::size_t{m_events[code - 1].input_words};

            if (at + 1 + words > Words)
                return false;

            Payload firing{};
            std::copy_n(run.begin() + static_cast<std::ptrdiff_t>(at), 1 + words, firing.begin());

            if (!valid_payload(firing))
                return false;

            visit(firing);
            at += 1 + words;
            ++count;
        }

        return count > 0 && std::all_of(run.begin() + static_cast<std::ptrdiff_t>(at), run.end(),
                                        [](std::uint32_t word) { return word == 0; });
    }

    bool valid_run(const Payload& run) const {
        return each_period_firing(run, [](const Payload&) {});
    }

    bool decode_run(const Payload& run, std::vector<Payload>& out) const {
        return each_period_firing(run, [&](const Payload& firing) { out.push_back(firing); });
    }

    /// Visits every firing a valid merged run stands for, period by period, each with its period's creation time.
    template <class Visit> void each_firing(const Payload& run, Visit&& visit) const {
        if (!valid_run(run))
            return;

        for (std::uint32_t period = 0; period < (run[0] & 0xffff); ++period) {
            each_period_firing(run, [&](Payload firing) {
                if (const auto index = creation_word(firing); index < Words)
                    firing[index] = run[2] + period * run[1];

                visit(firing);
            });
        }
    }

    /// Index of the first word after a valid event's recorded inputs.
    std::size_t input_end(const Payload& payload) const {
        return m_events[payload[0] - 1].input_words + 1u;
    }

    /// Whether `event` records its creation time: every event of a pausable game but a reaction, which applies a
    /// timeline event and is not local input, so a pause never skips it.
    bool creates(const Event& event) const {
        return m_creation && event.entry == Entry::Event;
    }

    /// Words a valid event's creating device records after its inputs.
    std::size_t reserved_words(const Payload& payload) const {
        const auto& event = m_events[payload[0] - 1];
        return event.timed + creates(event);
    }

    /// Index of a valid event's creation time word, in a game that records it; `Words` otherwise.
    std::size_t creation_word(const Payload& payload) const {
        if (!m_creation || !valid_payload(payload) || !creates(m_events[payload[0] - 1]))
            return Words;

        return input_end(payload) + m_events[payload[0] - 1].timed;
    }

    /// Index of a valid timed event's time word; `Words` for any other payload.
    std::size_t recorded_time_word(const Payload& payload) const {
        if (!valid_payload(payload) || !m_events[payload[0] - 1].timed)
            return Words;

        return m_events[payload[0] - 1].input_words + 1u;
    }

    std::uint32_t event_time() const {
        if (m_entry == no_entry)
            throw std::runtime_error("event time outside event");

        const auto& event = m_events[m_entry];
        if (!event.timed)
            throw std::runtime_error("event does not record its time");

        return m_words[event.input_words];
    }

    /// Field `index` as the running event's writes left it, for its arithmetic.
    std::uint32_t read(std::uint32_t index) const {
        if (!m_state || index >= m_field_count)
            throw std::runtime_error("field read outside invocation or bounds");

        return value(*m_state, index);
    }

    /// Field `index` before the running event, as its guards and operands read it; an id field's whole 6-byte id.
    std::uint64_t operand(std::uint32_t index) const {
        if (!m_before || index >= m_field_count)
            throw std::runtime_error("field read outside invocation or bounds");

        return load_value(*m_before, placement(index));
    }

    /// The units of field `index` the device's open transactions reserve to give: its own rules may not spend them.
    std::uint32_t outgoing(std::size_t index) const {
        return index < m_context.outgoing.size() ? m_context.outgoing[index] : 0;
    }

    /// The room in field `index` its open transactions reserve for units to come: its own rules may not fill it.
    std::uint32_t incoming(std::size_t index) const {
        return index < m_context.incoming.size() ? m_context.incoming[index] : 0;
    }

    void set(std::uint32_t index, std::uint64_t value) {
        if (!m_mutable || !m_state || index >= m_field_count || m_fields[index].readonly)
            throw std::runtime_error("field mutation outside action or immutable info");

        const auto global = m_fields[index].scope == FieldScope::Global;

        // A merge action writes global state only; the build refuses one that writes anything else.
        if (m_writes == Writes::Global && !global)
            m_valid = false;

        // A value its width cannot hold is outside the declared range too: the action fails as it would at the end.
        if (m_valid && !(global && (m_writes == Writes::Final || m_global_failed)) && !assign(*m_state, index, value))
            fail(index);
    }

    /// An action's arithmetic fails on field `index`: the whole action, or with a split only its global writes.
    void fail(std::uint32_t index) {
        if (m_writes != Writes::Whole && m_writes != Writes::Global && m_fields[index].scope == FieldScope::Global)
            m_global_failed = true;
        else
            m_valid = false;
    }

    std::uint32_t capture(std::uint32_t code, std::uint32_t element) const {
        if (m_entry == no_entry)
            throw std::runtime_error("capture outside event");

        for (const auto& descriptor : captures(m_events[m_entry])) {
            if (descriptor.code != code)
                continue;

            if (element >= descriptor.count)
                break;

            if (descriptor.payload_word) {
                // The authority judges a global read against the committed value of its owner's history.
                if (m_judged) {
                    if (const auto* read = global_read(code); read)
                        if (const auto committed = m_judged->global(read->code))
                            return *committed;
                }

                return m_words[descriptor.payload_word - 1 + element];
            }

            if (m_context.id.sequence == 0)
                break;

            return detail::bounded_capture(
                detail::capture_word(m_context, static_cast<std::uint32_t>(m_entry + 1), code, element),
                descriptor.min, descriptor.max);
        }

        throw std::runtime_error("invalid event capture");
    }

    /// The running event's global read with capture code `code`, if that capture is one.
    const Read* global_read(std::uint32_t code) const {
        const auto* read = read_of(m_events[m_entry], code);
        return read && read->kind == Observation::Global ? read : nullptr;
    }

    /// The running partial-root runtime LVar `target`, and its slot index; outside one, or for a bad slot, it throws.
    std::pair<const Lvar&, std::uint32_t> lvar_slot(std::uint32_t target, std::uint32_t slot) const {
        if (!m_reads || target >= m_target_count)
            throw std::runtime_error("LVar access outside a partial-root runtime rule");

        const auto& lvar = m_lvars[target];
        if (slot < lvar.first || slot - lvar.first >= lvar.slots)
            throw std::runtime_error("LVar slot out of range");

        return {lvar, slot - lvar.first};
    }

    /// An environment LVar's joined value from `Reads`, reported to `Effects`; a local one is this class's own word.
    std::uint32_t lvar_value(std::uint32_t target, std::uint32_t slot) const {
        const auto [lvar, index] = lvar_slot(target, slot);
        const auto& definition = m_target_definitions[target];
        if (!definition.external)
            return static_cast<std::uint32_t>(load_value(*m_before, component_placement(lvar, index)));

        const auto value = m_reads->lvar(definition.field.code, slot);
        m_effects->read(definition.field.code, slot, value);
        return value;
    }

    void contribute(std::uint32_t target, std::uint32_t slot, std::uint32_t value) {
        const auto [lvar, index] = lvar_slot(target, slot);
        if (!m_mutable || lvar.component == no_component)
            throw std::runtime_error("LVar contribution outside action or without a component");

        const auto at = component_placement(lvar, index);
        const auto component = static_cast<std::uint32_t>(load_value(*m_state, at));
        const auto& bounds = m_target_definitions[target].field.bounds;

        switch (lvar.kind) {
        case LvarKind::Flag:
            m_valid = m_valid && value == 1;
            break;
        case LvarKind::Max:
            m_valid = m_valid && value >= bounds.min && value <= bounds.max;
            break;
        case LvarKind::Counter:
        case LvarKind::Keyed:
            m_valid = m_valid && value <= 0xffffffffu - component;
            break;
        }

        if (!m_valid)
            return;

        store_value(*m_state, at,
                    lvar.kind == LvarKind::Max    ? std::max(component, value)
                    : lvar.kind == LvarKind::Flag ? 1u
                                                  : component + value);
    }

    /// A request (`Entry::Request`) or timeline event (`Entry::Reaction`) from a partial-root runtime action, in its
    /// layout.
    void emit(Entry entry, std::uint32_t type, jac::Array data) {
        if (!m_mutable || !m_effects)
            throw std::runtime_error("message outside a partial-root runtime action");

        const auto declared = message_words(entry, type);
        if (!declared || data.length() != *declared)
            throw std::runtime_error("undeclared message or wrong data length");

        const auto words = *declared;

        std::array<std::uint32_t, record_words> buffer{};
        std::size_t at = 0;

        for (std::size_t i = 0; i < m_layout_count; ++i) {
            const auto& layout = m_layouts[i];
            if (layout.entry != entry || layout.type != type)
                continue;

            for (std::uint32_t j = 0; j < layout.count; ++j, ++at) {
                buffer[at] = word(data.get<double>(static_cast<std::uint32_t>(at)));
                m_valid = m_valid && buffer[at] >= layout.min && buffer[at] <= layout.max;
            }
        }

        if (!m_valid)
            return;

        if (entry == Entry::Request)
            m_effects->request(type, std::span(buffer).first(words));
        else
            m_effects->push_timeline_event(type, std::span(buffer).first(words));
    }

    /// @param before The state before the event, when `state` already holds a part of it (a merge action after the
    /// final part); `state` when not given.
    bool run(State& state, const Payload& payload, const ExecutionContext& context, unsigned phase,
             Writes writes = Writes::Whole, const State* before = nullptr) {
        if (!valid_payload(payload))
            return false;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto candidate = state;
        Invocation active(*this, candidate, std::nullopt, before ? before : &state);
        m_entry = payload[0] - 1u;
        m_words = std::span(payload).subspan(1);
        m_context = context;
        m_valid = true;
        m_writes = writes;
        m_global_failed = false;

        // A reaction applies timeline event n once, after n − 1: its history then holds n, whether its guard holds or
        // not.
        if (m_events[m_entry].entry == Entry::Reaction) {
            if (payload[1] <= timeline_events(candidate) || !store_value(candidate, timeline_placement(), payload[1]))
                return false;

        }

        m_machine.resetWatchdog();
        if (phase == 0) {
            ++m_logic_calls;
            if (!m_handler->template call<bool>(payload[0], 0))
                return false;
        }

        m_mutable = true;
        ++m_logic_calls;
        if (!m_handler->template call<bool>(payload[0], phase == 0 ? 1u : phase) || !m_valid)
            return false;

        for (std::size_t i = 0; i < m_field_count; ++i) {
            if (detail::within_setup_bounds(value(candidate, i), m_fields[i].field.bounds))
                continue;

            if (writes == Writes::Whole || writes == Writes::Global || m_fields[i].scope != FieldScope::Global)
                return false;

            m_global_failed = true;
        }

        // A split whose global writes failed keeps only its final part: the global fields stay as they were.
        if (m_global_failed) {
            for (std::size_t i = 0; i < m_field_count; ++i) {
                if (m_fields[i].scope == FieldScope::Global)
                    assign(candidate, i, value(state, i));
            }
        }

        state = candidate;
        return true;
    }
};

/**
 * @brief Load one class of a package: its logic, and the device adapter's range when one is given.
 *
 * Each phase's code is read from storage just before it is evaluated, so only one is held at a time.
 * @throws std::runtime_error If the code throws, its class code or ownership disagrees with the index, or a discard
 * game has stable events or an event without a word for its creation time.
 */
template <class Game>
std::unique_ptr<Game> load_class(const PackageIndex& index, const PackageCode& code, std::size_t class_index,
                                 std::optional<PackageIndex::Range> adapter, std::size_t memory_limit) {
    const auto logic = index.logic_range(class_index);
    auto game = std::make_unique<Game>([&] { return code(logic); },
                                       adapter ? typename Game::CodeReader([&] { return code(*adapter); })
                                               : typename Game::CodeReader(),
                                       memory_limit);

    if (game->class_id() != class_index + 1 || game->owner_scoped() != index.classes[class_index].owner_scoped)
        throw std::runtime_error("class code does not match package catalog");

    // The root class of a game with a full root runs the partial-root runtime on the root (`partial::RootPlay`): only
    // the singleton may.
    const auto root_class = index.execution == Package::Execution::BayouJs && index.classes[class_index].singleton &&
                            game->abi() == static_cast<std::uint32_t>(Package::Execution::Partial);

    if (game->abi() != static_cast<std::uint32_t>(index.execution) && !root_class)
        throw std::runtime_error("class logic does not match the package's execution ABI");

    game->reconcile_remotely(index.reconciliation);

    // A pausable game's events record when they were made, so an authority can skip those made while paused. The
    // partial-root runtime refuses input while paused instead and keeps every event, so its records have no creation
    // word.
    if (index.allow_pause && index.execution == Package::Execution::BayouJs && !root_class) {
        if (game->has_stable_events())
            throw std::runtime_error("a pausable game cannot have stable events: their effect cannot be taken back");

        game->record_creation();
    }

    return game;
}

} // namespace bricks::tet::bayou
