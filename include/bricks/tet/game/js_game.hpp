#pragma once

#include "bricks/tet/codec.hpp"
#include "bricks/tet/device_limits.hpp"
#include "bricks/tet/game/container.hpp"
#include "bricks/tet/game/setup.hpp"
#include "bricks/tet/hardware.hpp"
#include "bricks/tet/package.hpp"
#include "bricks/tet/render_api.hpp"
#include "bricks/tet/shared/values.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <algorithm>
#include <bitset>
#include <charconv>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet::bayou {

/// A full root's payload's second byte: what the first is (an event's code or a timeline event's type) and what follows
/// (docs/storage.md).
enum class PayloadMark : std::uint8_t { Event, TimelineEvent };

/**
 * @brief Time as one device sees it while it handles hardware input or renders. Never replicated.
 *
 * Rules never read it: a timed event records the game time once, and replay reads that record.
 */
struct DeviceTime {
    std::uint64_t now = 0;  ///< The device's local clock in ms, a hardware value.
    std::uint32_t game = 0; ///< Game time: how long the session has been running, by this device's timeline.
    std::uint32_t session = 0; ///< The session clock in ms, which `E` and `C` records hold (`partial::LocalRecords`).
    /// Game time left until a scheduled pause stops the session, by this device's timeline; none while none is
    /// scheduled (`Device::left`).
    std::optional<std::uint32_t> left{};
    bool paused = false;       ///< Local input is refused: loaded but not started, paused, or a root not yet paused again.
    bool provisioning = false; ///< The organizer prepares the game (docs/sessions.md#provisioning).
    /// The timeline events underway on this device, which the device adapter's `game.lasting` reads; none if null.
    const OngoingEvents* ongoing = nullptr;
};

/// Who may see a field, as declared (`local`, `neighborhood`, `global`, `environment`). See docs/state.md.
enum class FieldScope : std::uint8_t { Local = 1, Neighborhood = 2, Global = 3, Environment = 4 };

/// A field's numeric code (owner class × 65536 + field code), its declared scope and its declared range.
struct FieldDescription {
    std::uint32_t code = 0;
    FieldScope scope = FieldScope::Local;
    std::uint32_t min = 0;
    std::uint32_t max = 0xffffffffu;
};

/// A partial-root runtime LVar: its field, how it joins, its slots (one an entry of a `keyed` or `indexed` value) and a
/// Max's declared maximum.
struct LvarDescription {
    FieldDescription field{};
    LvarKind kind = LvarKind::Counter;
    std::uint32_t slots = 1;
    std::uint32_t max = 0xffffffffu;
};

/// One word of a class's own LVar component: its target's field code and kind, and the slot (an entry's index, else 0).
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
 * among the nearest. See docs/rules.md.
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
 * Codes are field codes (owner class × 65536 + field code); `slot` is an entry's index, else 0. What to
 * answer is the caller's: a device creating an event answers from what it has heard; one replaying a journaled event
 * answers LVar thresholds with the largest value, since a threshold that held stays true; a root replays the values
 * its record holds. See docs/architecture.md.
 */
class Reads {
  public:
    virtual ~Reads() = default;

    /// The joined value of LVar `code` at `slot`.
    virtual std::uint32_t lvar(std::uint32_t code, std::uint32_t slot) const = 0;

    /// The max or sum of neighborhood field `code` over the neighbors `among` covers, other than this device, or how many
    /// those are.
    virtual std::uint32_t neighborhood(Observation aggregate, std::uint32_t code, const NeighborQuery& among) const = 0;

    /// The neighbor `query` binds: its 6-byte id, or 0 if none matches.
    virtual DeviceId neighbor(const NeighborQuery&) const {
        return 0;
    }

    /// The value of field `code` that neighbor `owner` advertised last, a device id field's whole, or `absent` if it
    /// advertised none.
    virtual std::uint64_t neighbor_value(DeviceId, std::uint32_t, std::uint32_t absent) const {
        return absent;
    }

    /// The game time at which this device last heard neighbor `owner`, if it knows.
    virtual std::optional<std::uint32_t> heard(DeviceId) const {
        return std::nullopt;
    }

    /// The game time at which this device last heard the neighbor heard longest ago among those an aggregate covers, or
    /// nothing if it covers none.
    virtual std::optional<std::uint32_t> heard(Observation, std::uint32_t, const NeighborQuery&) const {
        return std::nullopt;
    }

    /// Shared value `slot` as this device shows it; nothing in replay, where a test of one that held stays true.
    virtual std::optional<std::int32_t> shared(std::uint32_t) const {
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

    /// A device's request of `type` to the root, its data in capture-name order at their widths.
    virtual void request(std::uint32_t type, std::span<const std::uint8_t> data) = 0;

    /// The root's timeline event of `type`, its data in capture-name order at their widths.
    virtual void push_timeline_event(std::uint32_t type, std::span<const std::uint8_t> data) = 0;

    /// A read of LVar `code` at `slot` that the rule made through `Reads`.
    virtual void read(std::uint32_t code, std::uint32_t slot, std::uint32_t value) = 0;

    /// A device's event starts transaction `type` with neighbor `owner` (0 when none is bound), sending `data` at their
    /// widths, its data then its offer; the event recorded `game_time`.
    virtual void start(std::uint32_t, DeviceId, std::span<const std::uint8_t>, std::uint32_t) {}

    /// A responder makes its answer of transaction `type`, its entries at their widths.
    virtual void reply(std::uint32_t, std::span<const std::uint8_t>) {}

    /// A device's event changes a shared value (docs/full-root.md).
    virtual void share(const shared::Part&) {}

    /// The rule's precondition, or postcondition, tests a shared value.
    virtual void test(const shared::Part&) {}

    /// In replay, event `code` follows, which a device made at session clock `made`.
    virtual void made(std::uint32_t, std::uint8_t) {}

    /// The rule wrote a value that is not an amount (`JsGame::quantity`), after the write.
    virtual void wrote(const Write&) {}
};

/**
 * @brief The mQuickJS engine, one arena, of a device's class and of the guest classes it hosts.
 *
 * It has one set of JS functions, the module's. They call the native ones of the class that runs: every class registers
 * the same functions in the same order, so a JS function means the same one for each.
 */
class JsEngine {
  public:
    /// One class in the engine: its native functions, which its destructor takes out.
    class Seat;

    explicit JsEngine(std::size_t memory_limit) {
        m_machine.setMemoryLimit(memory_limit);
        m_machine.initialize();
        m_machine.setWatchdogHandler([] { return true; });
    }

  private:
    using Callbacks = decltype(jac::detail::State::callbacks);

    jac::MachineBase m_machine;
    Seat* m_running = nullptr;
    std::optional<jac::Value> m_module; ///< The module the classes' logic uses, once the first class made it.
};

class JsEngine::Seat {
  public:
    explicit Seat(std::shared_ptr<JsEngine> engine) : m_engine(std::move(engine)) {}

    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;

    ~Seat() {
        if (m_engine->m_running != this)
            return;

        callbacks().clear();
        m_engine->m_running = nullptr;
    }

    jac::MachineBase& machine() const {
        return m_engine->m_machine;
    }

    /// Registers this class's native functions: the module `name`, which the engine's first class makes.
    void install(const std::string& name, const std::function<void(jac::Module&)>& builder) {
        enter();

        if (!m_engine->m_module) {
            machine().newModule(name, builder);
            m_engine->m_module = modules().template get<jac::Value>(name);
            return;
        }

        // Its JS functions are the first class's.
        jac::Module repeated(machine().context());
        builder(repeated);
        modules().set(name, *m_engine->m_module);
    }

    /// Leaves only exports `names` of the module to the code evaluated until the next class's `install`.
    void restrict(const std::string& name, std::initializer_list<const char*> names) {
        const jac::Object all(*m_engine->m_module);
        const auto kept = jac::Object::create(machine().context());
        for (const char* each : names)
            kept.set(each, all.template get<jac::Value>(each));

        modules().set(name, kept);
    }

    /// Before a call into JS: what it calls back is this class's, and its time starts now.
    void enter() {
        machine().resetWatchdog();

        if (m_engine->m_running == this)
            return;

        if (m_engine->m_running)
            callbacks().swap(m_engine->m_running->m_callbacks);

        callbacks().swap(m_callbacks);
        m_engine->m_running = this;
    }

  private:
    jac::Object modules() const {
        return machine().context().getGlobalObject().template get<jac::Object>("__mjaculusModules");
    }

    Callbacks& callbacks() const {
        return machine().context().state()->callbacks;
    }

    std::shared_ptr<JsEngine> m_engine;
    Callbacks m_callbacks; ///< This class's native functions while another runs.
};

/**
 * Runtime-loaded game logic, with an optional device adapter. Template arguments
 * are firmware capacity limits, never game schemas. Only compiler-generated
 * deterministic handlers may be installed; this is not a verifier for arbitrary
 * JavaScript callbacks. Logic and device adapter register in two sealed phases; see
 * docs/architecture.md.
 *
 * The instance must outlive its applications and is serialized with their
 * replicas. An exception aborts an admission or commit before persistence; one during a rebuild of the view leaves
 * the rebuild where it was.
 *
 * A full root's payload (docs/storage.md) is its bytes, in RAM as on the wire: a code byte and a mark
 * byte (`PayloadMark`), then by mark an event's recorded values at their widths, its game time if timed and its
 * creation time if it records one; or a timeline event's u16 number, the code byte its type, for a class without a
 * reaction to it. The rest is zero.
 */
/**
 * Called with a class's code (`JsGame::class_id`) and a handler's code, its line `event` in the names table
 * (docs/compiler.md), each time a rule's action applies, and its arm's too, and each time a transaction's check holds:
 * the simulator's rule coverage (`tet test --explore`, docs/tet.md#tet-test-folder---explore). Null on a device.
 */
inline void (*applied_probe)(std::uint32_t class_id, std::uint32_t handler) = nullptr;

template <std::size_t Fields = device_limits::fields, std::size_t Events = device_limits::events,
          std::size_t Targets = device_limits::targets, std::size_t Captures = device_limits::captures>
class JsGame final {
  public:
    /// A class's state: its values at their widths and offsets (docs/storage.md).
    using State = std::array<std::uint8_t, device_limits::state_bytes>;
    using Payload = std::array<std::uint8_t, device_limits::payload_bytes>;
    // 28 KiB on the MCU, as the routing game's sink with its truck guests needs about 26.3 KiB. Host words are wider;
    // this is an arena budget only, not a claim about whole-device RAM (bindings and replicas add overhead).
    static constexpr std::size_t arena_bytes = 7168 * sizeof(JSWord);
    /// Bytes of a partial-root runtime record's values after its code: at most a datagram.
    static constexpr std::size_t max_record_bytes = max_datagram_bytes;
    using RecordBytes = std::span<std::uint8_t, max_record_bytes>;

    /// What a partial-root runtime record runs: a class event, the root's rule for a request, a reaction to a
    /// timeline event, or by transaction type the responder's rule, the initiator's action when it settled, the
    /// initiator's test of its request on the answer, and the responder's making of its answer.
    enum class Entry : std::uint8_t { Event, Request, Reaction, Respond, Settled, Check, Answer };

    /// A lasting timeline event type: the type of its end, and where its data hold its length in seconds.
    struct Lasting {
        std::uint8_t type = 0;
        std::uint8_t end = 0;
        Placement length{};
    };

    /**
     * @brief One partial-root runtime input: an event code, a request type or a timeline event type, and the record's
     * values.
     *
     * `values` are what follows the code in the record: recorded inputs, recorded reads and, for a timed entry, the
     * game time, each at its width; exactly the bytes the entry declares (`record_bytes`).
     */
    struct Call {
        Entry entry = Entry::Event;
        std::uint32_t code = 0;
        std::span<const std::uint8_t> values{};
    };

    /// Applied: `state` changed. Refused: an invalid call or a false guard. Failed: the action broke a bound.
    enum class Outcome : std::uint8_t { Applied, Refused, Failed };

    /// What `execute` runs: the guard, then the action; the guard alone (`Applied` when it holds, the state
    /// unchanged); the action alone, as a responder runs its rule's action after its guard; or the event's merge.
    enum class Phases : std::uint8_t { Both, Guard, Action, Merge };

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
    /// spans at most `max_merge` ms.
    struct Tick {
        std::uint32_t code = 0;
        std::uint32_t period = 0;
        std::uint32_t max_merge = 0;
    };

    /// The shortest period of a tick (device-class.ts `minTickPeriod`).
    static constexpr std::uint32_t min_tick_ms = 100;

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
            switch (mark(payload)) {
            case PayloadMark::Event:
                break;
            case PayloadMark::TimelineEvent:
                // A timeline event without a reaction only raises the number its history holds.
                return game->valid_timeline_event(payload) && number(payload) > game->timeline_events(state);
            }

            if (!game->valid_payload(payload))
                return false;

            if (admission && !game->m_events[payload[0] - 1].reject_on_submit)
                return true;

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
            if (mark(payload) == PayloadMark::TimelineEvent) {
                if (game->valid_timeline_event(payload) && number(payload) > game->timeline_events(state))
                    store_value(state, game->timeline_placement(), number(payload));

                return;
            }

            game->run(state, payload, context, reconciliation ? 2 : 1);
        }
    };

    struct Resolve {
        JsGame* game;
        explicit operator bool() const {
            return true;
        }

        std::optional<StableContribution> operator()(const Payload& payload) const {
            switch (mark(payload)) {
            case PayloadMark::Event:
                break;
            case PayloadMark::TimelineEvent:
                return game->valid_timeline_event(payload) ? std::optional(StableContribution{}) : std::nullopt;
            }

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
    };

    /// Code of one registration phase, read only when that phase is evaluated; empty for none.
    using CodeReader = std::function<std::string()>;

    /**
     * @param logic Generated game logic. It registers only logic, which is sealed before the device adapter runs.
     * @param adapter Device adapter, if any. It has only what `adapter_module` leaves it.
     * @throws std::runtime_error If either throws, calls the other phase's exports, or the logic is incomplete.
     */
    JsGame(const std::string& logic, const std::optional<std::string>& adapter, std::size_t memory_limit = arena_bytes)
        : JsGame(CodeReader([&] { return logic; }), adapter ? CodeReader([&] { return *adapter; }) : CodeReader(),
                 memory_limit) {}

    /// Reads each phase's code just before evaluating it, so that only one is held in RAM at a time.
    JsGame(const CodeReader& logic, const CodeReader& adapter, std::size_t memory_limit = arena_bytes)
        : JsGame(logic, adapter, std::make_shared<JsEngine>(memory_limit)) {}

    /// Into `engine`, beside the classes it holds.
    JsGame(const CodeReader& logic, const CodeReader& adapter, std::shared_ptr<JsEngine> engine)
        : m_seat(std::move(engine)) {
        m_seat.machine().setWatchdogTimeout(std::chrono::milliseconds(2000));
        m_seat.install("tet-bayou", [&](jac::Module& module) { install(module); });
        m_seat.machine().eval(logic(), "logic.js");

        if (!m_configured || !m_handler)
            throw std::runtime_error("incomplete Bayou game logic");

        m_phase = Phase::Adapter;

        if (adapter) {
            adapter_module();
            const auto code = adapter();
            m_state_line = state_line(code);
            m_seat.machine().eval(code, "adapter.js");
        }

        m_phase = Phase::Sealed;
        // Long enough for a JS callback's work on the slowest device (docs/screens.md): past it, the logic
        // fails as `Error::Logic` wherever it runs, never as a refused event on some devices only.
        m_seat.machine().setWatchdogTimeout(std::chrono::milliseconds(1000));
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

    /// The execution ABI the logic declared: 1 runs on Bayou replicas, the format version (`format_version`) in the
    /// partial-root runtime.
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
                .slot = slot};
    }

    /**
     * Value `index` of `state`, whole at its width and offset: scalar field `index`, or past the fields own component
     * `index - field_count()`, the order in which frames name values, each at its width
     * (docs/radio.md).
     */
    std::uint64_t value(const State& state, std::size_t index) const {
        return load_value(state, placement(index));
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

    /**
     * Whether value `index` changes by amounts, which a transaction holds back as a difference: a number field, or a
     * Sum's component. A device id, a Flag field, a scheduled event's due time and a Flag or Max component are written
     * whole, and their writes are told to `Effects::wrote` (docs/rules.md#transactions).
     */
    bool quantity(std::size_t index) const {
        if (index >= m_field_count)
            return m_lvars[component_of(index - m_field_count).first].kind == LvarKind::Counter;

        return !m_fields[index].whole && placement(index).width <= 4;
    }

    /// Bytes of the value `write` carries, as a held part records it: a field's or a component's width, a container
    /// element's whole bytes, or none. Nothing if `write` names no value or container of this class.
    std::optional<std::size_t> write_bytes(const Write& write) const {
        using Kind = Write::Kind;
        const auto value = write.kind == Kind::Set || write.kind == Kind::Raise || write.kind == Kind::Max;

        if (value ? write.target >= m_field_count + m_component_count || quantity(write.target) ||
                        (write.kind != Kind::Set) != (write.target >= m_field_count)
                  : write.target >= m_containers.size() || write.kind > Kind::Put)
            return std::nullopt;

        if (write.kind == Kind::Set || write.kind == Kind::Max)
            return placement(write.target).width;

        if (write.kind == Kind::Append || write.kind == Kind::Put)
            return (std::size_t{m_containers[write.target].bits} + 7) / 8;

        return 0;
    }

    /// Makes `write` again on `state`, as the rule made it: false, and `state` as it may be, if it no longer applies (a
    /// full stack, an empty list's pop, a value its width cannot hold).
    bool apply(State& state, const Write& write) const {
        using Kind = Write::Kind;

        if (!write_bytes(write))
            return false;

        switch (write.kind) {
        case Kind::Set:
            return assign(state, write.target, write.value);
        case Kind::Raise:
            return assign(state, write.target, 1);
        case Kind::Max:
            return assign(state, write.target, std::max(value(state, write.target), write.value));
        case Kind::Append:
            return container::append(state, m_containers[write.target], write.value);
        case Kind::Pop:
            return container::pop(state, m_containers[write.target]);
        case Kind::Clear:
            container::clear(state, m_containers[write.target]);
            return true;
        case Kind::Put:
            return container::put(state, m_containers[write.target], write.at, write.value);
        }

        return false;
    }

    /// The class's containers, in their order, which `Write::target` names.
    std::span<const ContainerLayout> containers() const {
        return m_containers;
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
     * Bytes of the data of request `type` (`Entry::Request`) or timeline event `type` (`Entry::Reaction`), each value at
     * its width, or nothing if the class does not know the type: the root class's rule gives a request's, a sender's
     * layout otherwise; every class registers every timeline event's (partial-root runtime).
     */
    std::optional<std::size_t> data_bytes(Entry entry, std::uint32_t type) const {
        if (entry == Entry::Request) {
            if (const auto rule = find(Entry::Request, type))
                return m_events[*rule].input_bytes;
        }

        if (entry == Entry::Respond) {
            const auto* side = transaction(type, TransactionRole::Responder);
            return side ? std::optional(side->sent_bytes()) : std::nullopt;
        }

        return entry == Entry::Event ? std::nullopt : message_bytes(entry, type);
    }

    /// Bytes of the data of the widest timeline event this class registered, 0 if none.
    std::size_t widest_timeline_event() const {
        std::size_t widest = 0;

        for (std::size_t i = 0; i < m_layout_count; ++i) {
            if (m_layouts[i].entry == Entry::Reaction)
                widest = std::max(widest, message_bytes(Entry::Reaction, m_layouts[i].type).value_or(0));
        }

        return widest;
    }

    /**
     * Bytes of the values a record of entry `entry` and `code` holds after its code (`Call::values`): its recorded
     * inputs and reads, then its game time if timed (docs/storage.md); for an entry the class does
     * not run, its data. Nothing for no such entry.
     */
    std::optional<std::size_t> record_bytes(Entry entry, std::uint32_t code) const {
        if (const auto index = find(entry, code))
            return values_bytes(m_events[*index]);

        return data_bytes(entry, code);
    }

    /// `record_bytes` without the game time a timed entry ends with: the values `inputs` keeps.
    std::optional<std::size_t> input_bytes(Entry entry, std::uint32_t code) const {
        if (const auto index = find(entry, code))
            return m_events[*index].input_bytes;

        return data_bytes(entry, code);
    }

    /// Scalar field `index` (a state index): its code and scope.
    FieldDescription field(std::size_t index) const {
        return describe(m_fields.at(index));
    }

    /// Monotonic field `index` (a ledger target): its code and scope.
    FieldDescription target(std::size_t index) const {
        return describe(m_target_definitions.at(index));
    }

    /// The package's shared values, the same in every class.
    std::span<const shared::Slot> shared() const {
        return m_shared;
    }

    /// The package's values of devices and their counts, the same in every class (docs/full-root.md).
    const shared::Devices& devices() const {
        return m_devices;
    }

    /// Whether the game has shared values, or counts of devices: then its devices write and hold them.
    bool shares() const {
        return !m_shared.empty() || !m_devices.empty();
    }

    /// Monotonic field `index` as a partial-root runtime LVar.
    LvarDescription lvar_description(std::size_t index) const {
        if (m_abi != partial_abi || index >= m_target_count)
            throw std::out_of_range("no such LVar");

        const auto& lvar = m_lvars[index];
        return {.field = target(index),
                .kind = lvar.kind,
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
     * `reads` and, if the reaction schedules, `game_time`; without one, or when its poll fails, a `TimelineEvent` mark.
     * Nothing if this class does not know the timeline event, `data` are not its data's bytes, or the reaction reads
     * and there is no `reads`.
     */
    std::optional<Payload> timeline_event(std::uint32_t number, std::uint32_t type, std::span<const std::uint8_t> data,
                                          std::uint32_t game_time, const Reads* reads = nullptr) const {
        const auto bytes = message_bytes(Entry::Reaction, type);

        if (m_abi != bayou_abi || number == 0 || number > 0xffff || !bytes || *bytes != data.size())
            return std::nullopt;

        Payload mark{static_cast<std::uint8_t>(type), static_cast<std::uint8_t>(PayloadMark::TimelineEvent)};
        store_value(mark, {.offset = 2, .width = 2}, number);
        const auto index = find(Entry::Reaction, type);

        if (!index)
            return mark;

        const auto& event = m_events[*index];

        if (event.input_bytes != 2 + data.size() + event.observed_bytes || (event.observed_bytes && !reads))
            return std::nullopt;

        Payload out{static_cast<std::uint8_t>(*index + 1)};
        store_value(out, {.offset = 2, .width = 2}, number);
        std::ranges::copy(data, out.begin() + 4);

        // A failed poll skips the reaction, as under a partial root: the history still holds the timeline event.
        try {
            if (!record_reads(event, out, {}, game_time, reads))
                return std::nullopt;
        } catch (const std::runtime_error&) {
            return mark;
        }

        out = record_time(out, game_time);
        return valid_payload(out) ? std::optional(out) : std::nullopt;
    }

    App application() {
        return {.initial = {},
                .check = {.game = this},
                .apply = {.game = this},
                .reconcile = {.game = this, .reconciliation = true},
                .resolve_stable = {.game = this},
                .admit = {.game = this, .admission = true},
                .owner_scoped = m_owner_scoped};
    }

    // Resolve each owner's setup independently. The loaded class never retains
    // a device's baseline, setup row, MAC or external environment values.
    State initial(const SetupContext& setup = {}, std::span<const SetupEntry> external = {}) const {
        State result{};
        for (std::size_t i = 0; i < m_field_count; ++i)
            store_value(result, placement(i), setup_value(m_fields[i], setup, external));

        // Containers start empty, an array full of its fill (docs/storage.md).
        for (const auto& layout : m_containers)
            container::clear(result, layout);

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

    // The package id (u64), the class id (u32), the initial state's bytes and the monotonic fields' setup values (u32
    // each), little endian. Pass this to NativeJournal's SetupBytes parameter. The cache's existing 64-bit object
    // identity is local journal metadata; it is not added to Bayou packets.
    static constexpr std::size_t setup_bytes = 8 + 4 + device_limits::state_bytes + 4 * Targets;

    template <class Journal, class ReplicaType>
    bool recover(Journal& journal, ReplicaType& replica, std::uint64_t package_id, std::uint32_t class_id,
                 const SetupContext& setup = {}, std::span<const SetupEntry> external = {}) {
        if (class_id != m_class_id)
            return false;

        constexpr std::uint16_t targets_at = 12 + device_limits::state_bytes;
        const auto target = [](std::size_t i) { return Placement{.offset = static_cast<std::uint16_t>(targets_at + 4 * i), .width = 4}; };

        return journal.recover(
            replica,
            [&](std::span<std::uint8_t, setup_bytes> bytes) {
                const auto state = initial(setup, external);
                const auto stable = initial_targets(setup, external);
                store_value(bytes, {.offset = 0, .width = 8}, package_id);
                store_value(bytes, {.offset = 8, .width = 4}, class_id);
                std::ranges::copy(state, bytes.begin() + 12);

                for (std::size_t i = 0; i < Targets; ++i)
                    store_value(bytes, target(i), stable[i]);

                return true;
            },
            [&](ReplicaType& replica_to_set, std::span<const std::uint8_t, setup_bytes> bytes) {
                if (load_value(bytes, {.offset = 0, .width = 8}) != package_id ||
                    load_value(bytes, {.offset = 8, .width = 4}) != class_id)
                    return false;

                State state{};
                std::array<std::uint32_t, Targets> stable{};
                std::copy_n(bytes.begin() + 12, state.size(), state.begin());

                for (std::size_t i = 0; i < Targets; ++i)
                    stable[i] = static_cast<std::uint32_t>(load_value(bytes, target(i)));

                for (std::size_t i = 0; i < m_field_count; ++i) {
                    const auto value = load_value(state, placement(i));
                    if (value < m_fields[i].field.bounds.min || value > m_fields[i].field.bounds.max)
                        return false;
                }

                if (std::any_of(state.begin() + static_cast<std::ptrdiff_t>(m_state_bytes), state.end(),
                                [](std::uint8_t byte) { return byte != 0; }))
                    return false;

                for (std::size_t i = m_target_count; i < Targets; ++i) {
                    if (stable[i] != 0)
                        return false;
                }

                return replica_to_set.initialize(state, stable);
            });
    }

    /**
     * Device adapters record input words once; replay never invokes them. The event translation function (the
     * `adapter` export) is called as `adapter(event, now)` and can read the device's game time; a timed event records
     * that game time. A guest class's event translation function runs on a host during a visit and is called as
     * `adapter(event, now, host)`, where `host` is the host's MAC as a device id.
     */
    std::optional<Payload> input(const std::string& event, const State& state, DeviceTime time,
                                 std::optional<DeviceId> host = std::nullopt, const Reads* reads = nullptr,
                                 EventParameters parameters = {}) {
        if (!m_adapter)
            return std::nullopt;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto snapshot = state;
        Invocation active(*this, snapshot, time);
        m_seat.enter();
        const auto values = adapter_input(event, time, host, parameters);
        if (values.length() == 0)
            return std::nullopt;

        const auto code = word(values.template get<double>(0u));

        // The event translation function supplies the inputs, not the reads, times or reactions the device records.
        if (code == 0 || code > m_event_count || m_events[code - 1].entry != Entry::Event ||
            m_events[code - 1].encounter != Encounter::None || m_events[code - 1].period != 0 || m_later.test(code - 1) ||
            values.length() - 1 > m_events[code - 1].adapter_inputs)
            throw std::runtime_error("invalid event payload from the event translation function");

        const auto& made = m_events[code - 1];
        Payload payload{static_cast<std::uint8_t>(code)};
        const auto inputs = std::span(payload).subspan(2);

        for (std::uint32_t i = 1; i < values.length(); ++i) {
            if (!store_value(inputs, input_placement(made, i - 1), id(values.template get<double>(i))))
                throw std::runtime_error("invalid event payload from the event translation function");
        }

        if (!record_reads(made, payload, state, time.game, reads) || !valid_payload(payload))
            throw std::runtime_error("invalid event payload from the event translation function");

        return record_time(payload, time.game);
    }

    /**
     * Write the game time into a timed event's time word; any other payload is returned unchanged.
     * Every local submission passes through `record`, so the recorded time is always the creating device's.
     */
    Payload record_time(Payload payload, std::uint32_t game_time) const {
        if (valid_payload(payload) && m_events[payload[0] - 1].timed)
            store_value(payload, {.offset = time_offset(payload), .width = 4}, game_time);

        return payload;
    }

    /**
     * Write what the creating device records: its game time into a timed event, and, in a Bayou history, whose root
     * discards events made while paused, the session clock into every event. See docs/sessions.md.
     */
    Payload record(Payload payload, std::uint32_t game_time, TimePoint session_time) const {
        payload = record_time(payload, game_time);

        if (const auto at = creation_offset(payload))
            store_value(payload, {.offset = *at, .width = 4}, session_time);

        return payload;
    }

    /**
     * Every event of a Bayou history but a stable one records the session clock at its creation, so an authority can
     * tell whether the session was paused then, in its payload after its inputs and its game time. Called once after
     * loading, for every class of a game under `"liveCorrections"`.
     * @throws std::runtime_error If an event leaves no room for it in its payload.
     */
    void record_creation() {
        for (std::size_t i = 0; i < m_event_count; ++i) {
            if (creates_when_recording(m_events[i]) && 2 + values_bytes(m_events[i]) + 4 > device_limits::payload_bytes)
                throw std::runtime_error("an event leaves no payload room for its creation time");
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

    /// Session clock at which a valid event was created, in a game that records it.
    std::optional<TimePoint> created(const Payload& payload) const {
        const auto at = creation_offset(payload);
        return at ? std::optional(static_cast<TimePoint>(load_value(payload, {.offset = *at, .width = 4})))
                  : std::nullopt;
    }

    /**
     * Game with a full root: scheduled event `code` (`due`) as its device submits it, with its reads from `reads`. Its
     * guard and recorded time are checked like any event's. Without `reads` an event that reads is refused.
     */
    std::optional<Payload> scheduled(std::uint8_t code, const State& state, std::uint32_t game_time,
                                     const Reads* reads) const {
        return made(code, state, game_time, reads);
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

    /// The root class's runtime params, those of every class of the game.
    std::span<const RuntimeParam> params() const {
        return m_params;
    }

    /// The root class's event that changes `param` to `value`, or nothing if it is out of its range.
    Call change(const RuntimeParam& param, std::uint32_t value, RecordBytes out) const {
        const auto width = value_width(param.bounds.max);
        store_value(out, {.width = width}, value);
        return Call{.code = param.event, .values = out.first(width)};
    }

    /// The root's event of step `step` of the game's schedule that sends a timeline event, if it has one
    /// (docs/rules.md#schedule).
    std::optional<Call> step(std::size_t step) const {
        const auto found = std::ranges::find(m_steps, step, &std::pair<std::size_t, std::uint8_t>::first);
        return found == m_steps.end() ? std::nullopt : std::optional(Call{.code = found->second});
    }

    /// The scheduled event that is due at this game time, the earliest by its due time and then by its code.
    std::optional<std::uint8_t> due(const State& state, std::uint32_t game_time) const {
        std::optional<std::uint8_t> out;
        std::uint64_t first = std::uint64_t{game_time} + 1;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            const auto field = m_events[i].due_field;
            // The arms of a scheduled event share its due time; it fires as its first arm.
            if (field == no_due_field || m_events[i].spends || m_later.test(i))
                continue;

            const auto at = value(state, field);

            if (at != 0 && at < first) {
                first = at;
                out = static_cast<std::uint8_t>(i + 1);
            }
        }

        return out;
    }

    /// The event that spends the timer of scheduled event `code` (`due`) once that is refused: all it does is clear the
    /// due time. Nothing for a timer whose rule is never refused.
    std::optional<std::uint8_t> spending(std::uint8_t code) const {
        for (std::size_t i = 0; i < m_event_count; ++i) {
            if (m_events[i].spends && m_events[i].due_field == m_events[code - 1].due_field)
                return static_cast<std::uint8_t>(i + 1);
        }

        return std::nullopt;
    }

    bool has_renderer() const {
        return m_renderer.has_value();
    }

    /**
     * Keeps the lists of setup names that the device adapter reads, of `lists` (`Setup::names`: each a `key` and its
     * `names`): those that name the entries of a value it reads (`entries()`), or a `setup.key` param's (`name()`).
     * Only those are kept on the device, and only for a game whose adapter reads them (docs/screens.md).
     */
    template <class Lists> void setup_names(const Lists& lists) {
        m_setup_names.clear();

        for (const auto& list : lists) {
            const auto reads = std::ranges::any_of(m_entries, [&](const auto& item) { return item.list == list.key; }) ||
                               std::ranges::any_of(m_key_params, [&](const auto& item) { return item.second == list.key; });
            if (reads)
                m_setup_names.emplace_back(list.key, list.names);
        }
    }

    /**
     * Makes the render's `api`: an object that `bind`, the board's hand-written binding, fills with the device type's
     * methods (`RenderApi`). Without a render, nothing. Once per loaded class, before its first render.
     */
    void bind(const std::function<void(RenderApi&)>& binding) {
        if (!m_renderer || !binding)
            return;

        m_seat.enter();
        const auto context = m_seat.machine().context();
        auto api = jac::Object::create(context);
        RenderApi out(context, api);
        binding(out);
        m_render_api = std::move(api);
    }

    /**
     * Runs the render, `render(event, api, ctx, dt)`, on a read-only snapshot that is thrown away: `event` why it runs
     * (`RenderEvent`), as an object with `kind` and that kind's fields; `api` the board's render API (`bind`), an empty
     * object before one was bound; `ctx` the render's own values, from the adapter's `context`, kept across renders and
     * pauses for the whole run; `dt` the ms since the last render. It reads the game through `game`: its state, params,
     * values of the game and times, and `game.paused`, `game.provisioning` and `game.guest`, the guest on the reader
     * (`guest`). Returns the delay in ms until the frame it asks for, or nothing to wait for an event. None of it is
     * replicated, journaled or replayed. `reads` gives the environment's and other owners' LVars the adapter reads;
     * without it they read 0.
     * @throws std::runtime_error If it throws, or returns anything but a number or undefined.
     */
    std::optional<std::uint32_t> render(const State& state, DeviceTime time, const std::optional<Guest>& guest = {},
                                        const RenderEvent& event = {}, std::uint32_t dt = 0,
                                        const Reads* reads = nullptr) {
        if (!m_renderer || m_state)
            throw std::runtime_error("renderer unavailable or recursive game invocation");

        auto snapshot = state;
        Invocation active(*this, snapshot, time);
        m_reads = reads;
        m_guest = &guest;
        m_seat.enter();
        const auto context = m_seat.machine().context();

        if (!m_render_api)
            m_render_api = jac::Object::create(context);

        if (!m_render_context)
            m_render_context = jac::Object::create(context);

        const auto out = m_renderer->template callThis<jac::Value>(*m_renderer_self, event_object(event, guest),
                                                                   *m_render_api, *m_render_context,
                                                                   static_cast<double>(dt));

        if (out.isUndefined())
            return std::nullopt;

        if (!out.isNumber())
            throw std::runtime_error("render returns the ms until its next frame, or undefined");

        const auto delay = out.template to<double>();

        // Infinity waits for an event; NaN or a delay past the past asks for the next frame at once.
        if (delay == std::numeric_limits<double>::infinity())
            return std::nullopt;

        if (!(delay > 0))
            return 0u;

        return static_cast<std::uint32_t>(std::min<double>(delay, std::numeric_limits<std::uint32_t>::max()));
    }

    /**
     * The device's state, whether its adapter reads it or not, as `name=value` pairs, separated by spaces, in the order of
     * the class's groups: a number or a Flag (0 or 1), the class's own Flags and Sums and the game's values kept as LVars
     * as this device knows them by `reads`, and a container as its size, `#n`; without `reads`, no LVar. Empty without a
     * device adapter. For the console's `state` (docs/console.md), from the adapter's last line (`state_line`), which
     * the engine never holds.
     */
    std::string state_text(const State& state, const Reads* reads = nullptr) {
        if (m_state_line.empty())
            return {};

        auto snapshot = state;
        Invocation active(*this, snapshot, std::uint32_t{0});
        m_reads = reads;
        std::string out;
        std::istringstream words(m_state_line);

        for (std::string read; words >> read;) {
            const auto at = read.find(':'), kind_at = read.rfind(':');
            if (at == std::string::npos || at == kind_at)
                throw std::runtime_error("invalid adapter state line");

            const auto name = read.substr(0, at);
            const auto index = static_cast<std::uint32_t>(std::stoul(read.substr(at + 1, kind_at - at - 1)));
            const auto kind = std::stoul(read.substr(kind_at + 1));
            if (kind >= 3 && !reads)
                continue;

            const auto value = kind == 2   ? container::size(snapshot, m_containers.at(index))
                               : kind >= 3 ? lvar_value(index, 0)
                                           : load_value(snapshot, placement(index));
            out += (out.empty() ? "" : " ") + name + "=" + (kind == 2 ? "#" : "") + std::to_string(value);
        }

        return out;
    }

    /// What the console's `state` names, of an adapter's code: its last line, `//tet-state <name>:<index>:<kind> ...`
    /// (adapter-core.ts `stateLine`); empty without one.
    static std::string state_line(const std::string& code) {
        constexpr std::string_view mark = "//tet-state ";
        const auto at = code.rfind(mark);
        if (at == std::string::npos)
            return {};

        const auto end = code.find('\n', at);
        return code.substr(at + mark.size(), end == std::string::npos ? std::string::npos : end - at - mark.size());
    }

    /**
     * Partial-root runtime: hardware input as a complete event record in `out`, or nothing if the event translation
     * function (the `adapter` export) ignores it. It returns the event code and its inputs as for `input`; the device
     * then records its reads and, for a timed event, its game time. Replay never calls it. A guest class's runs on a
     * host during a visit, `host` its MAC (`adapter(event, now, host)`). A hardware event's `parameters` reach its
     * handler as an object after `now`, `on.<event>(now, { <name>: <value>, ... })`, and are recorded only as the inputs
     * the handler passes on to the game's event.
     * @throws std::runtime_error If the event translation function returns an invalid event or supplies values that
     * the device records.
     */
    std::optional<Call> input(const std::string& event, const State& state, DeviceTime time, const Reads& reads,
                              RecordBytes out, std::optional<DeviceId> host = std::nullopt,
                              EventParameters parameters = {}) {
        if (!m_adapter)
            return std::nullopt;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        std::uint32_t code = 0;
        {
            auto snapshot = state;
            Invocation active(*this, snapshot, time);
            m_reads = &reads;
            m_seat.enter();
            const auto values = adapter_input(event, time, host, parameters);
            if (values.length() == 0)
                return std::nullopt;

            code = word(values.template get<double>(0u));
            if (code == 0 || code > m_event_count || m_events[code - 1].encounter != Encounter::None ||
                m_events[code - 1].period != 0 || m_later.test(code - 1) ||
                values.length() - 1 > m_events[code - 1].adapter_inputs)
                throw std::runtime_error("invalid event payload from the event translation function");

            std::fill_n(out.begin(), m_events[code - 1].input_bytes, 0);

            for (std::uint32_t i = 1; i < values.length(); ++i) {
                if (!store_value(out, input_placement(m_events[code - 1], i - 1), id(values.template get<double>(i))))
                    throw std::runtime_error("invalid event payload from the event translation function");
            }
        }

        // Outside the invocation: the reads may call the poll function.
        const auto call = complete(code, state, time.game, reads, out);

        if (!call)
            throw std::runtime_error("invalid event payload from the event translation function");

        return call;
    }

    /**
     * Partial-root runtime: scheduled event `code` (`due`) as a complete record in `out`. It records no inputs from the
     * event translation function, only its reads and its game time.
     */
    std::optional<Call> scheduled(std::uint8_t code, const State& state, std::uint32_t game_time, const Reads& reads,
                                  RecordBytes out) const {
        return complete(code, state, game_time, reads, out);
    }

    /// The next arm of branched event or tick `code` after it, tried when its guard does not hold; nothing after the
    /// last, or for an event that does not branch.
    std::optional<std::uint32_t> next_arm(std::uint32_t code) const {
        if (code == 0 || code > m_event_count || m_events[code - 1].next_arm == 0 ||
            m_events[code - 1].next_arm > m_event_count)
            return std::nullopt;

        return m_events[code - 1].next_arm;
    }

    /**
     * Partial-root runtime: arm `code` of the event `from` made, in `out`, which holds `from`'s values: its inputs from
     * the event translation function are `from`'s, and its reads and game time are recorded for it. Nothing if a value
     * is out of its range.
     */
    std::optional<Call> arm(std::uint32_t code, const Call& from, const State& state, std::uint32_t game_time,
                            const Reads& reads, RecordBytes out) const {
        if (code == 0 || code > m_event_count || from.code == 0 || from.code > m_event_count)
            return std::nullopt;

        const auto& source = m_events[from.code - 1];
        const auto& target = m_events[code - 1];
        std::array<std::uint64_t, device_limits::captures> inputs{};
        const auto count = std::min<std::size_t>({source.adapter_inputs, target.adapter_inputs, inputs.size()});

        for (std::size_t i = 0; i < count; ++i)
            inputs[i] = load_value(from.values, input_placement(source, i));

        std::fill_n(out.begin(), target.input_bytes, 0);

        for (std::size_t i = 0; i < count; ++i) {
            if (!store_value(out, input_placement(target, i), inputs[i]))
                return std::nullopt;
        }

        return complete(code, state, game_time, reads, out);
    }

    /**
     * Partial-root runtime: of the arms of `call`'s event from it on, in order, the first that `holds` (its guard, on
     * the state the caller checks), remade in `out`; the first arm's call when none does, which its caller then refuses
     * as it would any event whose guard is false. `call` itself when its event does not branch. An arm whose reads
     * fail or are out of range is skipped, as a false guard.
     */
    template <class Holds>
    std::optional<Call> first_arm(const Call& call, const State& state, std::uint32_t game_time, const Reads& reads,
                                  RecordBytes out, Holds&& holds) const {
        if (!next_arm(call.code))
            return call;

        auto last = call;

        for (auto code = std::optional(call.code); code; code = next_arm(*code)) {
            std::optional<Call> made;

            try {
                made = *code == call.code ? std::optional(call) : arm(*code, last, state, game_time, reads, out);
            } catch (const std::runtime_error&) {
                // A failed poll: like a false guard.
            }

            if (!made)
                continue;

            if (holds(*made))
                return made;

            last = *made;
        }

        return last.code == call.code ? std::optional(last) : arm(call.code, last, state, game_time, reads, out);
    }

    /**
     * Game with a full root: arm `code` of event `from`, as its device submits it: `from`'s inputs from the event
     * translation function, and its own reads from `reads` and game time. Nothing if a value is out of its range, or it
     * reads and there is no `reads`.
     */
    std::optional<Payload> arm(std::uint32_t code, const Payload& from, const State& state, std::uint32_t game_time,
                               const Reads* reads) const {
        if (m_abi != bayou_abi || code == 0 || code > m_event_count || !valid_payload(from))
            return std::nullopt;

        const auto& source = m_events[from[0] - 1];
        const auto& target = m_events[code - 1];
        Payload payload{static_cast<std::uint8_t>(code)};
        const auto count = std::min(source.adapter_inputs, target.adapter_inputs);

        for (std::size_t i = 0; i < count; ++i) {
            if (!store_value(std::span(payload).subspan(2), input_placement(target, i),
                             load_value(std::span(from).subspan(2), input_placement(source, i))))
                return std::nullopt;
        }

        if ((target.observed_bytes && !reads) || !record_reads(target, payload, state, game_time, reads))
            return std::nullopt;

        payload = record_time(payload, game_time);
        return valid_payload(payload) ? std::optional(payload) : std::nullopt;
    }

    /// Partial-root runtime: the class's `onEnter` and `onLeave` events, each arm its own, in the order the build ranked
    /// them (`api.encounter`'s rank): a binding's arms in source order.
    std::vector<Trigger> triggers() const {
        std::vector<Trigger> out;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            if (m_events[i].encounter == Encounter::None)
                continue;

            const auto* binding = first_binding(m_events[i]);
            out.push_back(
                {.code = static_cast<std::uint32_t>(i + 1), .kind = m_events[i].encounter, .query = query(*binding)});
        }

        std::ranges::stable_sort(out, {}, [this](const Trigger& trigger) { return m_events[trigger.code - 1].rank; });
        return out;
    }

    /// Partial-root runtime: the class's ticks, in code order.
    std::vector<Tick> ticks() const {
        std::vector<Tick> out;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            // A branched tick fires as its first arm, which tries the next ones.
            if (m_events[i].period != 0 && !m_later.test(i))
                out.push_back({.code = static_cast<std::uint32_t>(i + 1),
                               .period = m_events[i].period,
                               .max_merge = m_events[i].max_merge});
        }

        return out;
    }

    /**
     * Partial-root runtime: tick `code` firing at `game_time`, as a complete record in `out`: its binding is the nearest
     * match, and its reads and game time are recorded as for any event. Nothing if `code` is no tick or a word is out of
     * its range.
     */
    std::optional<Call> tick(std::uint32_t code, const State& state, std::uint32_t game_time, const Reads& reads,
                             RecordBytes out) const {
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

        m_seat.enter();
        const auto values = m_poller->template call<jac::Object>(static_cast<double>(now), *m_hardware);

        for (std::uint32_t i = 0; i < m_physical_count; ++i) {
            const auto given = values.template get<jac::Value>(m_physical_names[i]);
            if (!given.isNumber() && !given.isBool())
                throw std::runtime_error("the poll function gave no number for " + m_physical_names[i]);

            const auto value = given.isBool() ? (given.template to<bool>() ? 1.0 : 0.0) : given.template to<double>();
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
                                  const Reads& reads, RecordBytes out) const {
        if (code == 0 || code > m_event_count || m_events[code - 1].encounter == Encounter::None)
            return std::nullopt;

        const Forced forced(reads, owner);
        return complete(code, state, game_time, forced, out);
    }

    /**
     * Partial-root runtime: the reaction to timeline event `type`, as the record its device replays, or nothing if this
     * class does not react to it. `values` are the timeline event's data, then the physical values the reaction reads:
     * a device applying the timeline event gives the data alone and `reads`, which supply the physical values; a
     * replaying one gives both, as its `L` record holds them. A reaction that schedules records the device's game time
     * when it applied the timeline event.
     */
    std::optional<Call> reaction(std::uint32_t type, std::span<const std::uint8_t> values, std::uint32_t game_time,
                                 RecordBytes out, const Reads* reads = nullptr) const {
        return typed(Entry::Reaction, type, values, game_time, out, reads);
    }

    /**
     * Partial-root runtime: the responder's rule for an offer of transaction `type`, as the record its device replays,
     * or nothing if this class does not respond to it. `values` are the offer's data, then the physical values the rule
     * reads, as for `reaction`: data alone with `reads` when the device answers the offer, both when it replays its `A`
     * record.
     */
    std::optional<Call> respond(std::uint32_t type, std::span<const std::uint8_t> values, RecordBytes out,
                                const Reads* reads = nullptr, std::uint32_t game_time = 0) const {
        return typed(Entry::Respond, type, values, game_time, out, reads);
    }

    /**
     * Partial-root runtime: the initiator's action when transaction `type` settled (`Entry::Settled`), its test of its
     * request on the answer (`Entry::Check`, its guard only), or the responder's
     * making of its answer (`Entry::Answer`, its action only, which calls `reply`), reading the transaction's words:
     * the data and the offer, and for `Settled` and `Check` the answer after them. Nothing if the class declares none.
     */
    std::optional<Call> outcome(Entry entry, std::uint32_t type, std::span<const std::uint8_t> data,
                                RecordBytes out) const {
        if (entry != Entry::Settled && entry != Entry::Check && entry != Entry::Answer)
            return std::nullopt;

        return typed(entry, type, data, 0, out, nullptr);
    }

    /// Partial-root runtime: the name of transaction `type` this class starts, the event that starts it, if it does.
    const std::string* trade_name(std::uint32_t type) const {
        for (std::size_t i = 0; i < m_transaction_count; ++i) {
            if (m_transactions[i].type == type && m_transactions[i].role == TransactionRole::Initiator)
                return &m_transaction_names[i];
        }

        return nullptr;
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
    std::optional<Call> typed(Entry entry, std::uint32_t type, std::span<const std::uint8_t> values,
                              std::uint32_t game_time, RecordBytes out, const Reads* reads) const {
        const auto index = find(entry, type);

        if (!index)
            return std::nullopt;

        const auto& event = m_events[*index];
        const std::size_t data = event.input_bytes - event.observed_bytes;

        // Its inputs, with its game time if it is timed (a held mark's response, docs/storage.md), or its data alone
        // with `reads`.
        const auto whole = values.size() == values_bytes(event);

        if (values.size() != event.input_bytes && !whole && (values.size() != data || !reads))
            return std::nullopt;

        std::ranges::copy(values, out.begin());

        for (std::size_t i = 0; values.size() == data && i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture >= event.capture_begin &&
                observation.capture < event.capture_begin + event.capture_count)
                store_value(out, m_captures[observation.capture].at(0), reads->physical(observation.code));
        }

        if (event.timed && !whole)
            store_value(out, {.offset = event.input_bytes, .width = 4}, game_time);

        return Call{.entry = entry, .code = type, .values = out.first(values_bytes(event))};
    }

  public:
    /// Partial-root runtime: the recorded inputs of a valid `call`, its values without the game time a timed entry
    /// ends with.
    std::span<const std::uint8_t> inputs(const Call& call) const {
        const auto index = find(call.entry, call.code);
        return index ? call.values.first(std::min<std::size_t>(call.values.size(), m_events[*index].input_bytes))
                     : call.values;
    }

    /// Who applies the merge of event `code`, if it has one.
    std::optional<shared::Application> merge(std::uint32_t code) const {
        const auto index = find(Entry::Event, code);
        return index && m_events[*index].merge ? std::optional(m_events[*index].application) : std::nullopt;
    }

    /**
     * Partial-root runtime: run one record on `state`, its guard and then its action, as the device or root that owns
     * the state.
     *
     * Random captures draw from `context` as in Bayou (owner identity and local sequence). LVar thresholds read
     * `reads`; requests, timeline events and LVar reads go to `effects` while the call runs (see `Effects`). A
     * contribution changes the class's own component words in `state`, so it is journaled with the record. All of the
     * action's writes apply or none; a write clamps to its field's bounds (`clamps`,
     * docs/full-root.md).
     * @throws std::runtime_error If this is not a partial-root runtime class, or the logic throws or times out; `state`
     * is then unchanged.
     */
    Outcome execute(State& state, const Call& call, const ExecutionContext& context, const Reads& reads,
                    Effects& effects, Phases phases = Phases::Both) {
        if (m_abi != partial_abi)
            throw std::runtime_error("not a partial-root runtime class");

        const auto index = find(call.entry, call.code);
        if (!index || !valid_values(m_events[*index], call.values))
            return Outcome::Refused;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto candidate = state;
        Invocation active(*this, candidate, std::nullopt, &state);
        m_entry = *index;
        m_values = call.values;
        m_context = context;

        // What open transactions hold back never keeps a timer from being spent: a part that starts it lands later.
        if (m_events[*index].spends)
            m_context.outcomes = nullptr;

        m_ongoing = context.ongoing;
        m_reads = &reads;
        m_effects = &effects;
        m_shares.clear();
        m_valid = true;
        m_seat.enter();
        ++m_logic_calls;
        const auto code = static_cast<std::uint32_t>(*index + 1);
        const auto guarded = phases == Phases::Both || phases == Phases::Guard;
        // A guard that read a container past its size is false (docs/storage.md). It holds only if it holds on every
        // outcome of what open transactions hold back.
        if (guarded && tested(code, true) != true)
            return Outcome::Refused;

        if (phases == Phases::Guard) {
            if (applied_probe && m_events[*index].entry == Entry::Check)
                applied_probe(m_class_id, code);

            return Outcome::Applied;
        }

        const auto action = phases != Phases::Merge    ? rule_arm(code)
                            : m_events[*index].merge ? std::optional<std::uint32_t>(m_events[*index].merge)
                                                     : std::nullopt;
        if (!action)
            return Outcome::Refused;

        m_mutable = true;
        ++m_logic_calls;
        if (!handle(*action, 1) || !m_valid)
            return Outcome::Failed;

        // A field the action changed keeps the units and the room its open transactions reserve; one that a correction
        // left short of them fails nothing else.
        for (std::size_t i = 0; i < m_field_count; ++i) {
            const auto& bounds = m_fields[i].field.bounds;
            const auto was = value(state, i), at = value(candidate, i);

            if (!detail::within_setup_bounds(at, bounds) || (at < was && at - bounds.min < outgoing(i)) ||
                (at > was && bounds.max - at < incoming(i)))
                return Outcome::Failed;
        }

        state = candidate;

        if (applied_probe && phases != Phases::Merge) {
            applied_probe(m_class_id, code);

            if (*action != code)
                applied_probe(m_class_id, *action);
        }

        return Outcome::Applied;
    }

  private:
    /// The handler code of the running entry's action: entry `code`, or of a rule that branches the first of its arms
    /// whose guard holds on the state its action reads; nothing when none does.
    std::optional<std::uint32_t> rule_arm(std::uint32_t code) {
        const auto& entry = m_events[code - 1];

        if (entry.arm_count == 0)
            return code;

        // An arm whose test holds on some outcomes of what open transactions hold back and not on others refuses the
        // rule, so that replay, which knows of none, takes the arm the device took.
        for (std::uint32_t arm = entry.next_arm; arm < std::uint32_t{entry.next_arm} + entry.arm_count; ++arm) {
            const auto holds = tested(arm);

            if (holds != false)
                return holds ? std::optional(arm) : std::nullopt;
        }

        return std::nullopt;
    }

    /**
     * The guard of handler `code` on the state before the running event and on each of the context's outcomes
     * (`Outcomes`): true if it holds on all of them, false if on none, nothing if it differs. `counted`: its first run was counted in `logic_calls` already.
     */
    std::optional<bool> tested(std::uint32_t code, bool counted = false) {
        const auto once = [&] {
            m_valid = true;
            m_logic_calls += counted ? 0 : 1;
            counted = false;
            const auto holds = handle(code, 0) && m_valid;
            m_valid = true;
            return holds;
        };

        const auto holds = once();
        const auto* outcomes = m_context.outcomes;

        if (!outcomes)
            return holds;

        const auto* before = m_before;
        State outcome{};
        std::optional<bool> out = holds;

        for (std::size_t i = 0; i < outcomes->count() && out; ++i) {
            outcome = *before;
            outcomes->make(i, outcome);
            m_before = &outcome;

            if (once() != holds)
                out.reset();
        }

        m_before = before;
        return out;
    }

    /// Logic registers first and is sealed before the device adapter runs, so the device adapter cannot add or replace
    /// logic.
    enum class Phase { Logic, Adapter, Sealed };

    struct Definition {
        SetupField field{};
        bool external = false;
        bool readonly = false;
        FieldScope scope = FieldScope::Local;
        std::uint8_t offset = 0; ///< Its first byte in the state; it ends where the next field begins.
        bool whole = false;      ///< Written whole, never by amounts: a Flag, or a scheduled event's due time.
    };

    static constexpr std::uint16_t no_due_field = 0xffff;
    static constexpr std::uint16_t no_component = 0xffff;
    static constexpr std::size_t no_entry = static_cast<std::size_t>(-1);
    static constexpr std::uint32_t bayou_abi = 1;
    static constexpr std::uint32_t partial_abi = format_version;

    /// An entry of the handler: a class event, or (partial-root runtime) a request rule or a reaction, after the
    /// events.
    struct Event {
        StableContribution stable{};
        std::uint16_t capture_begin = 0;
        std::uint16_t capture_count = 0;
        std::uint16_t input_bytes = 0;    ///< Its recorded inputs' bytes: the `adapter` export's, then the reads.
        std::uint16_t observed_bytes = 0; ///< Bytes of the recorded reads among them.
        std::uint16_t adapter_inputs = 0; ///< Values the `adapter` export supplies.
        std::uint16_t due_field = no_due_field; ///< A scheduled event: the field holding its due game time.
        bool spends = false; ///< Only clears `due_field`, once the timer's rule is refused (`spending`).
        bool reject_on_submit = false;
        bool timed = false; ///< After the recorded inputs, a u32 holds the game time of its creation.
        Encounter encounter = Encounter::None;
        std::uint8_t rank = 0; ///< An encounter event's place in declaration order among the class's.
        std::uint8_t next_arm = 0; ///< An arm of a branched event or tick: the code of the next arm, 0 for the last.
                                   ///< Of a branched rule: its first arm's handler code.
        std::uint8_t arm_count = 0; ///< A branched rule's arms (`rule_arm`).
        std::uint8_t merge = 0;     ///< The handler code of an event's merge; 0 for none.
        shared::Application application = shared::Application::ManualHighSeverity; ///< Who applies that.
        Entry entry = Entry::Event;
        std::uint8_t type = 0;    ///< The request or timeline event type of a rule or reaction.
        std::uint32_t period = 0; ///< A tick: the runtime makes it every `period` ms of game time.
        std::uint32_t max_merge = 0; ///< A tick: the longest game time one merged run of it may span.
    };

    /// A monotonic field in the partial-root runtime: how it joins, its slots and where this class keeps its own
    /// component.
    struct Lvar {
        LvarKind kind = LvarKind::Counter;
        std::uint8_t width = 0;                 ///< Bytes of one slot's component.
        std::uint16_t slots = 1;                ///< One an entry of a `keyed` or `indexed` value; 1 otherwise.
        std::uint16_t component = no_component; ///< State offset of this class's component at slot 0.
    };

    /**
     * A recorded read: the device writes the value of capture `capture` when it creates the event. `code` is the field
     * code read, or for a binding (`Neighbor`) or a count of neighbors their class index. `slot` is an entry's index,
     * the range of a binding or an aggregate, or for `NeighborValue` and `Heard` the capture code of the binding or read it belongs to.
     */
    struct Read {
        std::uint16_t capture = 0; ///< Index into the class's capture definitions.
        Observation kind = Observation::Environment;
        std::uint8_t slot_field = 0; ///< One plus the scalar field holding the slot; 0 for the literal `slot`.
        std::uint8_t where_count = 0;  ///< Its neighbors' tests of advertised values, from `where_begin`.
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

        std::uint32_t neighborhood(Observation aggregate, std::uint32_t code,
                                   const NeighborQuery& among) const override {
            return m_base.neighborhood(aggregate, code, among);
        }

        DeviceId neighbor(const NeighborQuery&) const override {
            return m_owner;
        }

        std::uint64_t neighbor_value(DeviceId owner, std::uint32_t code, std::uint32_t absent) const override {
            return m_base.neighbor_value(owner, code, absent);
        }

        std::optional<std::uint32_t> heard(DeviceId owner) const override {
            return m_base.heard(owner);
        }

        std::optional<std::uint32_t> heard(Observation aggregate, std::uint32_t code,
                                           const NeighborQuery& among) const override {
            return m_base.heard(aggregate, code, among);
        }

        std::optional<std::int32_t> shared(std::uint32_t slot) const override {
            return m_base.shared(slot);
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
        std::uint64_t max = 0; ///< Past u32: device ids.
    };

    /**
     * Calls the logic's handler for entry `code` in `phase`. Whatever the logic throws, its time limit included, is the
     * hard error `Error::Logic`: every device runs the same logic on the same record and fails alike, so the game stops
     * rather than some devices refusing an event others apply (docs/screens.md).
     */
    bool handle(std::uint32_t code, unsigned phase) {
        try {
            return m_handler->template call<bool>(code, phase);
        } catch (const std::runtime_error& error) {
            throw HardError(Error::Logic, "game logic, handler " + std::to_string(code) + ": " + error.what());
        }
    }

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

        /// For a device adapter, with the device's game time and the time left until a scheduled pause.
        Invocation(JsGame& game, State& state, const DeviceTime& time) : Invocation(game, state, time.game) {
            game.m_game_left = time.left;
            game.m_paused = time.paused;
            game.m_provisioning = time.provisioning;
            game.m_ongoing = time.ongoing;
        }

        ~Invocation() {
            m_game.m_state = nullptr;
            m_game.m_before = nullptr;
            m_game.m_entry = no_entry;
            m_game.m_values = {};
            m_game.m_reads = nullptr;
            m_game.m_effects = nullptr;
            m_game.m_mutable = false;
            m_game.m_game_time.reset();
            m_game.m_game_left.reset();
            m_game.m_ongoing = nullptr;
            m_game.m_guest = nullptr;
            m_game.m_callback.containers.clear(); // Left by a callback that threw.
        }

      private:
        JsGame& m_game;
    };

    JsEngine::Seat m_seat;
    std::optional<jac::Function> m_handler;
    /**
     * The class's JS callbacks, as runtime-game.ts `installEnd` writes them: lines of tab-separated words, read anew for
     * each call, as they are small and a structure of them would not be. By first word:
     *
     *  - `m`, a part of the state, then each member's name and index * 8 + kind (`member_flag` and so on); a
     *    param the build fixes has `member_literal` alone, then its value;
     *  - `s`, the name, index and whether a callback may write it of each LVar that all devices share;
     *  - `e`, what the api of some callbacks may do, each: what, its name and code, how many
     *    items of data, and each one's name, minimum, maximum, count and whether it is a list;
     *  - `c`, a callback, by its number: the parts it names, the number of its `e` line or -, and each capture's path,
     *    code, count and whether it is a list.
     */
    std::string m_callbacks;
    /// The JS callback that runs.
    struct {
        std::uint32_t mode = 0;
        std::uint32_t effects = no_effects; ///< Its line of `e`, if it takes an api.
        bool pushed = false;             ///< Whether it pushed a timeline event.
        std::vector<jac::Value> containers; ///< The objects it was given for its containers.
    } m_callback;
    std::uint32_t m_method = 0; ///< The native function of the api's and the containers' methods.
    std::optional<jac::Function> m_renderer;
    std::optional<jac::Value> m_adapter;
    std::optional<jac::Value> m_renderer_self; ///< The `this` of the device adapter's functions.
    std::string m_state_line; ///< The names the console's `state` shows (`state_line`).
    std::optional<jac::Value> m_render_context; ///< `ctx`, the render's own values, from the adapter's `context`.
    std::optional<jac::Value> m_render_api;     ///< `api`, the device type's render API, once `bind` made it.
    std::optional<jac::Value> m_frame_event;    ///< `{ kind: "frame" }`, made once.
    std::optional<jac::Value> m_changed_event;  ///< `{ kind: "changed" }`, made once.
    std::optional<jac::Value> m_hardware; ///< What the poll function reads.
    std::vector<RuntimeParam> m_params;
    std::vector<std::pair<std::size_t, std::uint8_t>> m_steps; ///< Schedule steps by the root's event that sends them.
    std::vector<std::pair<std::string, std::uint32_t>> m_scheduled; ///< Scheduled events by name: their due field.
    std::vector<std::string> m_physical_names; ///< The physical fields it gives, in index order.
    std::optional<jac::Function> m_poller; ///< The device adapter's poll function, if it has one.
    std::vector<std::pair<std::string_view, jac::Value>> m_names; ///< Strings the render is given, made once.
    /// A `keyed` or `indexed` value of the game as the device adapter reads it (`adapter_game`).
    struct AdapterEntries {
        std::string name;
        std::uint32_t room = 0;
        std::uint32_t list = 0;           ///< The setup key of the list of setup names that names its entries; 0: none.
        std::vector<std::string> fixed{}; ///< Its names, if the game fixes them.
        std::vector<std::tuple<std::string, std::uint32_t, std::uint32_t>> fields{}; ///< Each field's name, index and kind.
    };
    std::vector<AdapterEntries> m_entries;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> m_key_params; ///< A `setup.key` param's field and its list's key.
    /// The lists of setup names the device adapter reads, by setup key (`setup_names`).
    std::vector<std::pair<std::uint32_t, std::vector<std::string>>> m_setup_names;
    std::bitset<Events> m_later{}; ///< By code less one: an arm after the first of a branched event or tick.
    std::array<Definition, Fields> m_fields{};
    std::array<Definition, Targets> m_target_definitions{};
    std::array<Lattice, Targets> m_targets{};
    std::array<Lvar, Targets> m_lvars{};
    std::vector<shared::Slot> m_shared;
    shared::Devices m_devices;
    std::array<Event, Events> m_events{};
    std::array<RandomCapture, Captures> m_captures{};
    std::array<Read, Captures> m_observations{};
    std::array<NeighborCondition, Captures> m_conditions{}; ///< The `where` tests of every binding, by binding.
    std::array<Layout, Captures> m_layouts{};
    std::array<PhysicalRange, Fields> m_physical{};
    std::size_t m_field_count = 0;
    std::size_t m_target_count = 0;
    std::size_t m_component_count = 0;
    std::vector<ContainerLayout> m_containers; ///< At most `Fields`, allocated only by a class that has any.
    std::size_t m_state_bytes = 0; ///< The bytes the layout places so far.
    std::size_t m_field_bytes = 0; ///< Where the scalar fields end.
    std::size_t m_event_count = 0; ///< Class events, the first entries.
    std::size_t m_entry_count = 0; ///< Events, then request rules and reactions.
    std::size_t m_capture_count = 0;
    std::size_t m_observation_count = 0;
    std::size_t m_condition_count = 0;
    std::size_t m_layout_count = 0;
    std::size_t m_physical_count = 0;
    /// The transaction sides this class takes; a class takes few, so a type's two sides fit with room to spare.
    std::array<TransactionSide, device_limits::transaction_sides> m_transactions{};
    std::array<std::string, device_limits::transaction_sides> m_transaction_names{}; ///< By `m_transactions` index: the event that starts it.
    std::size_t m_transaction_count = 0;
    bool m_configured = false;
    Phase m_phase = Phase::Logic;
    bool m_owner_scoped = false;
    std::uint32_t m_class_id = 0;
    std::uint32_t m_abi = bayou_abi;
    State* m_state = nullptr;
    const State* m_before = nullptr; ///< The state before the running event: what its operands read (atomic events).
    std::size_t m_entry = no_entry;            ///< The entry running, while one runs.
    std::span<const std::uint8_t> m_values{}; ///< Its recorded values, after its code (and mark).
    const Reads* m_reads = nullptr;           ///< Set only while a partial-root runtime record runs.
    Effects* m_effects = nullptr;
    std::vector<shared::Part> m_shares; ///< What the running rule changed of shared values.
    ExecutionContext m_context{};
    std::array<Lasting, 32> m_lasting{}; ///< The lasting timeline event types (`lasting`).
    std::size_t m_lasting_count = 0;
    /// The timeline events underway, which `active` reads: the rule's context's, or the device adapter's time's.
    const OngoingEvents* m_ongoing = nullptr;
    std::optional<std::uint32_t> m_game_time; ///< Set only while the `adapter` or `renderer` export runs.
    std::optional<std::uint32_t> m_game_left; ///< `DeviceTime::left`, while `m_game_time` is set.
    bool m_paused = false;       ///< `DeviceTime::paused`, as the device adapter last ran.
    bool m_provisioning = false; ///< `DeviceTime::provisioning`, as the device adapter last ran.
    const std::optional<Guest>* m_guest = nullptr; ///< The guest on the reader, while the render runs.
    const Sensors* m_sensors = nullptr;       ///< Set only while the poll function runs.
    bool m_mutable = false;
    bool m_valid = false;
    bool m_creation = false; ///< Every event records its session clock creation time (Bayou histories).
    std::uint64_t m_logic_calls = 0;

    /// `{ type, id, refused }` of a guest on the reader, its id and refusal undefined while unknown.
    jac::Value guest_object(const Guest& guest) {
        const auto context = m_seat.machine().context();
        const auto out = jac::Object::create(context);
        js_set(out, "type", interned(name(guest.type)).getVal());

        if (guest.id)
            js_set(out, "id", js_number(static_cast<double>(*guest.id)));

        if (!guest.refused.empty())
            js_set(out, "refused", interned(guest.refused).getVal());

        return out;
    }

    /// The render's `event`: the frame's and a change's made once, as they come most often; the others each time.
    jac::Value event_object(const RenderEvent& event, const std::optional<Guest>& guest) {
        const auto context = m_seat.machine().context();
        const auto made = [&](RenderEvent::Kind kind) {
            const auto out = jac::Object::create(context);
            js_set(out, "kind", interned(name(kind)).getVal());
            return out;
        };

        switch (event._kind) {
        case RenderEvent::Kind::Frame:
            if (!m_frame_event)
                m_frame_event = made(event._kind);

            return *m_frame_event;
        case RenderEvent::Kind::Changed:
            if (!m_changed_event)
                m_changed_event = made(event._kind);

            return *m_changed_event;
        case RenderEvent::Kind::TradeFailed: {
            const auto out = made(event._kind);
            const auto* trade = trade_name(event._trade.type);
            js_set(out, "trade", trade ? interned(*trade).getVal() : JS_UNDEFINED);
            js_set(out, "failure", interned(name(event._trade.why)).getVal());
            return out;
        }
        case RenderEvent::Kind::GuestDone: {
            const auto out = made(event._kind);
            js_set(out, "guest", guest ? guest_object(*guest).getVal() : JS_UNDEFINED);
            return out;
        }
        }

        return made(event._kind);
    }

    /// The JS string of `text`, a name with static storage, made the first time it is needed.
    const jac::Value& interned(std::string_view text) {
        for (const auto& [known, value] : m_names) {
            if (known == text)
                return value;
        }

        m_names.emplace_back(text, jac::Value::from(m_seat.machine().context(), text));
        return m_names.back().second;
    }

    std::uint32_t game_time() const {
        if (!m_game_time)
            throw std::runtime_error("game time outside a device adapter");

        return *m_game_time;
    }

    static std::uint32_t word(double value) {
        if (!std::isfinite(value) || value < 0 || value > 0xffffffffu || std::floor(value) != value)
            throw std::runtime_error("expected u32");

        return static_cast<std::uint32_t>(value);
    }

    /// A value a field or capture takes: a number, or a 6-byte device id. One too wide fails when it is written.
    static std::uint64_t id(double value) {
        if (!std::isfinite(value) || value < 0 || value > 0x1p53 || std::floor(value) != value)
            throw std::runtime_error("expected an integer");

        return static_cast<std::uint64_t>(value);
    }

    void registration(Phase phase) const {
        if (m_phase == Phase::Sealed)
            throw std::runtime_error("game registration is sealed");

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
     * Places `count` values of `definition` at the width and offset its `data` ends in
     * (docs/storage.md); width 0 for one kept outside the state. Keeps the offset in `definition` and
     * returns the width.
     */
    std::uint32_t place(jac::Array data, Definition& definition, std::uint32_t count) {
        const auto width = word(data.get<double>(10u));
        const auto offset = word(data.get<double>(11u));
        if (offset + width * count > device_limits::state_bytes)
            throw std::runtime_error("a field lies outside the class's state");

        definition.offset = static_cast<std::uint8_t>(offset);
        m_state_bytes = std::max<std::size_t>(m_state_bytes, offset + width * count);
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

    /// Where a game with a full root keeps the timeline event number a history holds: a u16 after the scalar fields
    /// and the containers.
    Placement timeline_placement() const {
        return {.offset = static_cast<std::uint8_t>(m_state_bytes), .width = 2};
    }

    static FieldDescription describe(const Definition& definition) {
        return {.code = definition.field.code,
                .scope = definition.scope,
                .min = definition.field.bounds.min,
                .max = definition.field.bounds.max};
    }

    /**
     * External fields take their baseline from `external`. So does a value of the game when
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
        jac::FunctionFactory ff(m_seat.machine().context());
        // Logic for the partial-root runtime passes the format version third; Bayou logic passes nothing, which reads as
        // ABI 1.
        module.addExport("configure", ff.newFunction([this](bool owner, double code, jac::Value abi) {
            registration(Phase::Logic);
            if (m_configured)
                throw std::runtime_error("duplicate configuration");

            m_class_id = word(code);
            if (m_class_id == 0)
                throw std::runtime_error("invalid class code");

            m_abi = abi.isUndefined() ? bayou_abi : word(abi.to<double>());
            if (m_abi != bayou_abi)
                require_format("this game's logic", m_abi);

            m_configured = true;
            m_owner_scoped = owner;
        }));
        // field(definition), a scalar field; field([capacity, bits, min, max, fill, offset], kind), a container of
        // ContainerKind `kind` after the scalar fields (docs/storage.md). Of a container only what
        // keeps it within the state is checked: the build guarantees the rest. field([kind, initial, low, high], 3), the
        // package's next shared value (docs/full-root.md), without an export of its own, as each takes room in
        // every engine. field([class, index, low, high], 4), the next value of devices: a number of a class's global
        // state; field([of, class, field, bounds, (field, low, high) for each], 5), the next count of them.
        module.addExport("field", ff.newFunction([this](jac::Array data, jac::Value kind) {
            registration(Phase::Logic);
            auto at = [&](unsigned i) { return word(data.get<double>(i)); };
            if (!kind.isUndefined() && word(kind.to<double>()) == 4) {
                if (m_devices.fields.size() == 255 || at(0) >= shared::Place::none || at(1) > 255)
                    throw std::runtime_error("value of devices capacity");

                // As the build makes them: a class's fields together, from 0 to at most 2^31 - 1, in at most
                // `Devices::max_bytes` bytes of the root's answer. `Devices` reads a malformed table out of bounds.
                const auto cls = static_cast<std::uint8_t>(at(0));
                const auto [first, count] = m_devices.of(cls);

                if (count && first + count != m_devices.fields.size())
                    throw std::runtime_error("values of devices of a class apart");

                if (at(2) > at(3) || at(3) > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()))
                    throw std::runtime_error("value of devices bounds");

                const shared::Field field{.cls = cls,
                                          .index = static_cast<std::uint8_t>(at(1)),
                                          .low = static_cast<std::int32_t>(at(2)),
                                          .high = static_cast<std::int32_t>(at(3))};
                std::size_t bytes = field.bytes();

                for (std::size_t i = first; i < first + count; ++i)
                    bytes += m_devices.fields[i].bytes();

                if (bytes > shared::Devices::max_bytes)
                    throw std::runtime_error("values of devices of a class over their bytes");

                m_devices.fields.push_back(field);
                return;
            }

            if (!kind.isUndefined() && word(kind.to<double>()) == 5) {
                if (at(0) > static_cast<std::uint32_t>(shared::Count::Of::Min) ||
                    m_shared.size() + m_devices.counts.size() >= 255 || at(1) >= shared::Place::none || at(2) > 255 ||
                    at(3) > 255)
                    throw std::runtime_error("count of devices capacity or kind");

                shared::Count count{.of = static_cast<shared::Count::Of>(at(0)),
                                    .cls = static_cast<std::uint8_t>(at(1)),
                                    .field = static_cast<std::uint8_t>(at(2)),
                                    .where = {}};

                for (unsigned i = 0; i < at(3); ++i)
                    count.where.push_back({.field = static_cast<std::uint8_t>(at(4 + 3 * i)),
                                           .low = static_cast<std::int32_t>(at(5 + 3 * i)),
                                           .high = static_cast<std::int32_t>(at(6 + 3 * i))});

                // A count reads fields of its class, registered before it.
                const auto of_class = [&](std::uint32_t code) {
                    return code < m_devices.fields.size() && m_devices.fields[code].cls == count.cls;
                };

                if (!m_devices.of(count.cls).second || (count.of != shared::Count::Of::Count && !of_class(count.field)) ||
                    !std::ranges::all_of(count.where, [&](const shared::Bound& bound) { return of_class(bound.field); }))
                    throw std::runtime_error("count of devices reads no field of its class");

                m_devices.counts.push_back(std::move(count));
                return;
            }

            if (!kind.isUndefined() && word(kind.to<double>()) == 3) {
                if (at(0) > static_cast<std::uint32_t>(shared::Kind::Bounded) || m_shared.size() == device_limits::game_values)
                    throw std::runtime_error("shared value capacity or kind");

                m_shared.push_back({.kind = static_cast<shared::Kind>(at(0)),
                                    .initial = static_cast<std::int32_t>(at(1)),
                                    .low = static_cast<std::int32_t>(at(2)),
                                    .high = static_cast<std::int32_t>(at(3))});
                return;
            }

            // A scalar field written whole (6): a Flag, which a held write sets rather than adds to.
            const auto whole = !kind.isUndefined() && word(kind.to<double>()) == 6;

            if (!kind.isUndefined() && !whole) {
                const ContainerLayout layout{.kind = static_cast<ContainerKind>(word(kind.to<double>())),
                                             .capacity = static_cast<std::uint8_t>(at(0)),
                                             .bits = static_cast<std::uint8_t>(at(1)),
                                             .offset = static_cast<std::uint8_t>(at(5)),
                                             .min = at(2),
                                             .fill = at(4),
                                             .max = id(data.get<double>(3u))};
                if (data.length() != 6 || m_containers.size() == Fields || layout.capacity == 0 || layout.bits == 0 ||
                    (layout.bits > 32 && layout.bits != 48) ||
                    layout.offset + layout.bytes() > device_limits::state_bytes)
                    throw std::runtime_error("invalid container");

                m_containers.push_back(layout);
                m_state_bytes = std::max<std::size_t>(m_state_bytes, layout.offset + layout.bytes());
                return;
            }

            const auto index = at(0);
            if (index != m_field_count || index >= Fields || m_component_count || m_layout_count ||
                !m_containers.empty())
                throw std::runtime_error("field capacity or ordering");

            m_fields[index] = read_definition(data);
            m_fields[index].whole = whole;
            place(data, m_fields[index], 1);
            m_field_bytes = m_state_bytes;
            ++m_field_count;
        }));
        // Bayou: target(definition, kind), a flag (0) or counter (2) in the stable ledger. Partial-root runtime:
        // target(definition, kind, slots, own) with the LvarKind codes; the entries of a `keyed` or `indexed` value
        // have a slot each, and `own` gives this class component words in its state, after the scalar fields.
        module.addExport("target", ff.newFunction([this](jac::Array data, double raw_kind, jac::Value slots,
                                                         jac::Value own) {
            registration(Phase::Logic);
            const auto index = word(data.get<double>(0u));
            const auto kind = word(raw_kind);
            const auto partial = m_abi == partial_abi;
            if (index != m_target_count || index >= Targets || (!partial && kind != 0 && kind != 2) ||
                kind > static_cast<std::uint32_t>(LvarKind::Counter) || partial == slots.isUndefined())
                throw std::runtime_error("target capacity or kind");

            m_target_definitions[index] = read_definition(data);
            if (kind == 0 && m_target_definitions[index].field.bounds.max > 1)
                throw std::runtime_error("invalid flag baseline");

            // Only a partial-root class's own components are in its state: a Flag one byte, a Max by its range, a
            // counter's component a u32, one a slot.
            const auto in_state = partial && own.to<bool>();
            const auto width = place(data, m_target_definitions[index], in_state ? word(slots.to<double>()) : 0);
            if (in_state && (kind == 0 ? width != 1 : kind != 1 && width != 4))
                throw std::runtime_error("a monotonic field's width does not match its kind");

            if (partial)
                m_lvars[index] = lvar(static_cast<LvarKind>(kind), word(slots.to<double>()), own.to<bool>(),
                                      m_target_definitions[index], width);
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
        // history whose first recorded value is the timeline event number and whose others are the timeline event's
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
                operation.due_field != no_due_field || first.empty() || !first[0].recorded || first[0].offset != 0 ||
                first[0].count != 1 || first[0].width() != 2 || first[0].min == 0)
                throw std::runtime_error("invalid reaction descriptor");

            operation.entry = Entry::Reaction;
            operation.type = static_cast<std::uint8_t>(code);
        }));
        // A capture of the last event: a random draw, or recorded (`recorded` 1) after the event's earlier ones, each
        // value at the width its maximum needs, a device id six bytes: captureDefinition(event, code, min,
        // max, count, recorded).
        module.addExport("captureDefinition", ff.newFunction([this](double event, double code, double min, double max,
                                                                    double count, double recorded) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0 || m_capture_count == Captures)
                throw std::runtime_error("capture capacity or ordering");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.timed)
                throw std::runtime_error("captures must be defined before the recorded time");

            if (operation.observed_bytes != 0)
                throw std::runtime_error("captures must be defined before the recorded reads");

            define_capture({.code = word(code),
                            .min = word(min),
                            .max = this->id(max),
                            .count = word(count),
                            .recorded = word(recorded) != 0});

            if (word(recorded) != 0)
                operation.adapter_inputs += static_cast<std::uint16_t>(word(count));
        }));
        // A capture of the last event that its device records after the inputs of the `adapter` export, in order, a
        // binding's or a device id field's six bytes: observe(event, code, min, max, kind, field code, slot field + 1
        // or 0, literal slot).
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
            const auto bound_max = id(max);
            // Only a binding's id and a bound neighbor's device id field are device ids.
            const auto wide = bound_max > 0xffff'ffffu;

            if (observation < static_cast<std::uint32_t>(Observation::Environment) ||
                observation > static_cast<std::uint32_t>(Observation::NeighborhoodCount) || index > m_field_count ||
                // LVars only under a partial root; the build emits global reads only under a full one.
                (observation == static_cast<std::uint32_t>(Observation::Environment) && m_abi == bayou_abi) ||
                (wide && observation != static_cast<std::uint32_t>(Observation::NeighborValue) &&
                 observation != static_cast<std::uint32_t>(Observation::Neighbor)) ||
                !valid_read(operation, static_cast<Observation>(observation), word(min), bound_max, word(field),
                            word(slot)))
                throw std::runtime_error("invalid recorded read descriptor");

            define_capture({.code = word(code), .min = word(min), .max = bound_max, .count = 1, .recorded = true});
            m_observations[m_observation_count++] = {.capture = static_cast<std::uint16_t>(m_capture_count - 1),
                                                     .kind = static_cast<Observation>(observation),
                                                     .slot_field = static_cast<std::uint8_t>(index),
                                                     .where_begin = static_cast<std::uint16_t>(m_condition_count),
                                                     .code = word(field),
                                                     .slot = word(slot)};
            operation.observed_bytes += m_captures[m_capture_count - 1].width();
        }));
        // A test of the last event's binding or aggregate, the read registered last, on a neighbor's advertised value of
        // field `field`: where(event, field code, min, max).
        module.addExport("where", ff.newFunction([this](double event, double field, double min, double max) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_observation_count == 0 ||
                m_condition_count == Captures || word(min) > word(max))
                throw std::runtime_error("invalid binding test");

            auto& binding = m_observations[m_observation_count - 1];
            if (!(binding.kind == Observation::Neighbor || aggregates(binding.kind)) || binding.capture < m_events[m_entry_count - 1].capture_begin ||
                binding.where_count == 0xff)
                throw std::runtime_error("invalid binding test");

            m_conditions[m_condition_count++] = {.code = word(field), .min = word(min), .max = word(max)};
            ++binding.where_count;
        }));
        // The last event is made when a neighbor enters (1) or leaves (2) its first binding, never by the device
        // adapter: encounter(event, kind).
        module.addExport("encounter", ff.newFunction([this](double event, double kind, double rank) {
            registration(Phase::Logic);
            const auto which = word(kind);
            if (word(event) != m_entry_count || m_entry_count != m_event_count || m_entry_count == 0 || which < 1 ||
                which > 2 || word(rank) > 0xff)
                throw std::runtime_error("invalid encounter descriptor");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.encounter != Encounter::None || operation.due_field != no_due_field ||
                operation.adapter_inputs != 0 || !first_binding(operation))
                throw std::runtime_error("invalid encounter descriptor");

            operation.encounter = static_cast<Encounter>(which);
            operation.rank = static_cast<std::uint8_t>(word(rank));
        }));
        // The last event is an arm of a branched event or tick, and `next` the arm the runtime tries after it when its
        // guard does not hold: arm(event, next). The device adapter submits only the first. A partial-root class's rule
        // `entry` whose action branches, after every entry: arm(entry, first, count), the handler codes of its arms.
        module.addExport("arm", ff.newFunction([this](double event, double next, jac::Value count) {
            registration(Phase::Logic);
            const auto to = word(next);
            if (!count.isUndefined()) {
                const auto arms = word(count.to<double>());
                const auto entry = word(event);
                if (m_abi != partial_abi || entry <= m_event_count || entry > m_entry_count || arms == 0 ||
                    to <= m_entry_count || to + arms > 0x100 || m_events[entry - 1].arm_count != 0)
                    throw std::runtime_error("invalid arm descriptor");

                m_events[entry - 1].next_arm = static_cast<std::uint8_t>(to);
                m_events[entry - 1].arm_count = static_cast<std::uint8_t>(arms);
                return;
            }

            if (word(event) != m_entry_count || m_entry_count != m_event_count || m_entry_count == 0 || to == 0 ||
                to > Events || to == m_entry_count || m_events[m_entry_count - 1].next_arm != 0 ||
                m_events[m_entry_count - 1].encounter != Encounter::None || m_later.test(to - 1))
                throw std::runtime_error("invalid arm descriptor");

            m_events[m_entry_count - 1].next_arm = static_cast<std::uint8_t>(to);
            m_later.set(to - 1);
        }));
        // The event's merge, and who applies it: merge(event, handler code after every entry's, application).
        module.addExport("merge", ff.newFunction([this](double event, double handler, double application) {
            registration(Phase::Logic);
            const auto at = word(event), code = word(handler), by = word(application);
            if (at == 0 || at > m_event_count || code <= m_entry_count || code > 0xff || by > 2)
                throw std::runtime_error("invalid merge descriptor");

            m_events[at - 1].merge = static_cast<std::uint8_t>(code);
            m_events[at - 1].application = static_cast<shared::Application>(by);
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
                m_entry_count == 0 || word(period) < min_tick_ms || word(max_merge) < word(period))
                throw std::runtime_error("invalid tick descriptor");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.period != 0 || operation.encounter != Encounter::None || operation.due_field != no_due_field ||
                operation.adapter_inputs != 0)
                throw std::runtime_error("invalid tick descriptor");

            operation.period = word(period);
            operation.max_merge = word(max_merge);
        }));
        // Partial-root runtime: this class takes side `role` (1 initiator, 2 responder) of transaction `type`, which
        // ends in `mode` (0 assumeFailed, 1 assumeSucceeded; plus 2 when the response writes, so that the responder holds its part
        // back until the initiator confirms) when its sides part, waits `giveUpAfter` ms and has the other side in
        // class `counterpart`; `name`, the event that starts it, names it to the render of a failed trade, and is given
        // only for a side the render can be told of, an initiator's of a class that is not a guest:
        // transaction(type, role, mode, giveUpAfter, counterpart[, name]). Before the class's events.
        module.addExport("transaction", ff.newFunction([this](double type, double role, double mode,
                                                              double give_up, double counterpart, jac::Value name) {
            registration(Phase::Logic);
            const auto code = word(type);
            const auto side = word(role);
            if (m_abi != partial_abi || m_entry_count != 0 || m_transaction_count == m_transactions.size() ||
                code == 0 || code > 0xff || side < 1 || side > 2 || word(mode) > 3 || word(give_up) == 0 ||
                word(counterpart) > 0xff || transaction(code, static_cast<TransactionRole>(side)))
                throw std::runtime_error("invalid transaction descriptor");

            m_transaction_names[m_transaction_count] = name.isUndefined() ? std::string{} : name.to<std::string>();
            m_transactions[m_transaction_count++] = {.type = static_cast<std::uint8_t>(code),
                                                     .role = static_cast<TransactionRole>(side),
                                                     .mode = static_cast<TransactionMode>(word(mode) & 1),
                                                     .give_up_ms = word(give_up),
                                                     .counterpart_class = word(counterpart),
                                                     .writes = (word(mode) & 2) != 0};
        }));
        // Partial-root runtime: the next word of the transaction side registered last: its range, one value at a time
        // (`count` 1). A data value, in capture-name order: transactionData(type, role, min, max, count). After the
        // data, an entry of the offer (`message` 1) or of the answer (2), with for a field its sender passes on the
        // field's index + 1, a field of this class when this side sends the message:
        // transactionData(type, role, min, max, count, message, field). One export for both, as each export costs the
        // device memory.
        module.addExport("transactionData", ff.newFunction([this](double type, double role, double min, double max,
                                                                  double count, jac::Value message, jac::Value field) {
            registration(Phase::Logic);
            auto* side = last_transaction(word(type), word(role));
            if (!side || word(count) != 1 || word(min) > word(max))
                throw std::runtime_error("invalid transaction data");

            if (message.isUndefined()) {
                if (side->data_count == side->data.size() || side->offer_count != 0 || side->answer_count != 0)
                    throw std::runtime_error("invalid transaction data");

                side->data[side->data_count++] = {.min = word(min), .max = word(max)};
                return;
            }

            const auto which = word(message.to<double>());
            const auto index = field.isUndefined() ? 0 : word(field.to<double>());
            const auto sends = (which == 1) == (side->role == TransactionRole::Initiator);
            if (which < 1 || which > 2 || index > 0xff || (sends && index > m_field_count) ||
                (which == 1 ? side->offer_count == side->offer.size() : side->answer_count == side->answer.size()))
                throw std::runtime_error("invalid transaction message");

            const TransactionSide::Datum datum{
                .min = word(min), .max = word(max), .field = static_cast<std::uint8_t>(index)};

            if (which == 1)
                side->offer[side->offer_count++] = datum;
            else
                side->answer[side->answer_count++] = datum;
        }));
        // Partial-root runtime: the next entry is a part of transaction `type`, `part` 0 when not given. The
        // responder's: its rule (0), whose captures are the data and the offer and then its physical reads, or its
        // making of its answer (1), whose action calls `reply`, with the data and the offer: respond(code, type, part).
        // The initiator's: its action when it settled (0), or its test of its request on the answer (1, or 2 when its
        // request's action takes amounts from the answer, so that it makes them at the accept); both
        // capture the data, the offer and the answer: settled(code, type, part). Two exports for the four, as each
        // export costs the device memory.
        module.addExport("respond", ff.newFunction([this](double code, double type, jac::Value part) {
            registration(Phase::Logic);
            const auto which = part.isUndefined() ? 0 : word(part.to<double>());
            if (which > 1)
                throw std::runtime_error("invalid transaction part");

            transaction_entry(word(code), which == 0 ? Entry::Respond : Entry::Answer, word(type),
                              TransactionRole::Responder);
        }));
        module.addExport("settled", ff.newFunction([this](double code, double type, jac::Value part) {
            registration(Phase::Logic);
            const auto which = part.isUndefined() ? 0 : word(part.to<double>());
            if (which > 2)
                throw std::runtime_error("invalid transaction part");

            transaction_entry(word(code), which == 0 ? Entry::Settled : Entry::Check, word(type),
                              TransactionRole::Initiator);

            for (auto& side : std::span(m_transactions).first(m_transaction_count)) {
                if (which != 0 && side.type == word(type) && side.role == TransactionRole::Initiator)
                    side.late = which == 2;
            }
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
            const auto values = word(count);
            const auto bayou = m_abi == bayou_abi;
            if (word(kind) > 1 || (bayou && entry == Entry::Request) || m_layout_count == Captures || code == 0 ||
                code > 0xff || word(min) > this->id(max) ||
                message_bytes(entry, code).value_or(0) + values * value_width(this->id(max)) > max_record_bytes ||
                (bayou && m_state_bytes + 2 > device_limits::state_bytes))
                throw std::runtime_error("invalid message layout");

            m_layouts[m_layout_count++] = {.entry = entry,
                                           .type = static_cast<std::uint8_t>(code),
                                           .count = static_cast<std::uint16_t>(values),
                                           .min = word(min),
                                           .max = this->id(max)};
        }));
        // lasting(type, end, offset, width): timeline event `type` lasts (docs/sessions.md#lasting-events); `end` is the
        // type of its end, which reactions take, with the same data, and its length in seconds is the data's `width`
        // bytes at `offset`. After its and its end's message layouts.
        module.addExport("lasting", ff.newFunction([this](double type, double end, double offset, double width) {
            registration(Phase::Logic);
            const auto code = word(type), ends = word(end);
            const auto bytes = message_bytes(Entry::Reaction, code);

            if (code == 0 || code > 0xff || ends == 0 || ends > 0xff || code == ends || !bytes ||
                message_bytes(Entry::Reaction, ends) != bytes || *bytes > Ongoing::max_data ||
                (word(width) != 1 && word(width) != 2 && word(width) != 4) ||
                word(offset) + word(width) > *bytes || lasting(code) || m_lasting_count == m_lasting.size())
                throw std::runtime_error("invalid lasting timeline event");

            m_lasting[m_lasting_count++] = {.type = static_cast<std::uint8_t>(code),
                                            .end = static_cast<std::uint8_t>(ends),
                                            .length = {.offset = static_cast<std::uint16_t>(word(offset)),
                                                       .width = static_cast<std::uint8_t>(word(width))}};
        }));
        // The time follows the recorded inputs, so an event defines it after its captures.
        module.addExport("recordTime", ff.newFunction([this](double event) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0)
                throw std::runtime_error("recorded time ordering");

            auto& operation = m_events[m_entry_count - 1];
            if (operation.timed || operation.stable.authorization != Authorization::None ||
                operation.input_bytes + 4u > capacity() || operation.entry == Entry::Request)
                throw std::runtime_error("invalid recorded time descriptor");

            operation.timed = true;
        }));
        // A scheduled event's device submits it once the game time reaches the time in its due field:
        // schedule(event, field). With a third argument, the event spends that timer instead (`spending`).
        module.addExport("schedule", ff.newFunction([this](double event, double code, jac::Value spends) {
            registration(Phase::Logic);
            if (word(event) != m_entry_count || m_entry_count == 0)
                throw std::runtime_error("schedule ordering");

            auto& operation = m_events[m_entry_count - 1];
            const auto field = word(code);
            if (!operation.timed || operation.adapter_inputs != 0 ||
                operation.due_field != no_due_field || operation.encounter != Encounter::None ||
                operation.entry != Entry::Event || field >= m_field_count || m_fields[field].readonly ||
                m_fields[field].field.bounds.min != 0 || m_fields[field].field.bounds.max != 0xffffffffu)
                throw std::runtime_error("invalid schedule descriptor");

            operation.due_field = static_cast<std::uint16_t>(field);
            operation.spends = !spends.isUndefined();
            m_fields[field].whole = true;
        }));
        // The root class's last event is the organizer's change of a runtime param, which pushes timeline event `type`:
        // param(event, type, [name, start]).
        module.addExport("param", ff.newFunction([this](double event, double type, jac::Value data) {
            registration(Phase::Logic);
            const auto inputs = m_entry_count ? captures(m_events[m_entry_count - 1]) : std::span<const RandomCapture>{};

            if (m_abi != partial_abi || word(event) != m_entry_count || inputs.size() != 1 || !inputs[0].recorded ||
                inputs[0].count != 1 || word(type) == 0 || word(type) > 0xff)
                throw std::runtime_error("invalid runtime param");

            const auto values = data.to<jac::Array>();
            m_params.push_back({.name = values.get<std::string>(0),
                                .event = static_cast<std::uint8_t>(m_entry_count),
                                .type = static_cast<std::uint8_t>(word(type)),
                                .start = word(values.get<double>(1)),
                                .bounds = {.min = inputs[0].min, .max = word(static_cast<double>(inputs[0].max))}});
        }));
        // step(event, step): the root class's event `event` sends the timeline event of step `step` of the schedule.
        module.addExport("step", ff.newFunction([this](double event, double step) {
            registration(Phase::Logic);

            if (m_abi != partial_abi || word(event) == 0 || word(event) > m_entry_count || word(step) >= 256)
                throw std::runtime_error("invalid schedule step");

            m_steps.emplace_back(word(step), static_cast<std::uint8_t>(word(event)));
        }));
        // install(handler, callbacks): the table of the class's JS callbacks, if it has any (`m_callbacks`).
        module.addExport("install", ff.newFunction([this](jac::Function handler, jac::Value callbacks) {
            registration(Phase::Logic);
            if (m_handler)
                throw std::runtime_error("duplicate game handler");

            m_handler = std::move(handler);
            if (!callbacks.isUndefined())
                m_callbacks = callbacks.toString();
        }));
        // game(tables): the `game` object a device adapter is given (`adapter_game`).
        module.addExport("game", ff.newFunction([this](std::string tables) {
            registration(Phase::Adapter);
            return adapter_game(tables);
        }));
        // adapter(on): a handler for each hardware event by its name, or one function of the name for all of them.
        module.addExport("adapter", ff.newFunction([this](jac::Value on) {
            registration(Phase::Adapter);
            if (m_adapter)
                throw std::runtime_error("duplicate event translation function");

            if (!on.isObject())
                throw std::runtime_error("the device adapter's handlers are no object");

            m_adapter = std::move(on);
        }));
        // renderer(render, self, context): the render, `self` its `this`, `context` the fresh copy of the adapter's
        // `context` that it and the handlers are given as `ctx`.
        module.addExport("renderer", ff.newFunction([this](jac::Function renderer, jac::Value self, jac::Value context) {
            registration(Phase::Adapter);
            if (m_renderer)
                throw std::runtime_error("duplicate renderer");

            m_renderer = std::move(renderer);
            m_renderer_self = std::move(self);
            m_render_context = context.isObject() ? std::move(context)
                                                  : jac::Value(jac::Object::create(m_seat.machine().context()));
        }));
        // poller(poll, tables): the poll function, called with the time and an object that reads the hardware, and only it.
        module.addExport("poller", ff.newFunction([this](jac::Function poller, std::string tables) {
            registration(Phase::Adapter);
            if (m_poller || m_physical_count == 0)
                throw std::runtime_error("a duplicate poll function, or one for a class without physical state");

            table_lines(tables, "physical", [&](Words names) {
                while (!names.done())
                    m_physical_names.push_back(names.next());

                return true;
            });

            if (m_physical_names.size() != m_physical_count)
                throw std::runtime_error("the device adapter names other physical state than the class");

            m_poller = std::move(poller);
            m_hardware = jac::Object::create(m_seat.machine().context());
            m_hardware->template to<jac::Object>().set("read", native_method(Method::Sense));
        }));
        // An operand reads the state before the event (atomic events): writes apply in order, reads never see them.
        // Shared value `code` (5, 6), which a precondition tests to be at least or at most `at`, if given. With other
        // `op`, container `code`'s size (0), element `at` (1), last element (2) or whether it holds `at` (3); past
        // its size a rule's read invalidates the rule (a guard is false, an action fails) and reads 0, a device
        // adapter's reads undefined (docs/storage.md).
        module.addExport("read", ff.newFunction([this](double code, jac::Value op, jac::Value at) {
            return field_read(m_before, code, op, at);
        }));
        // load(mode, callback), store(argument, mode, callback): the argument of JS callback `callback`, as plain objects,
        // and what the callback left in it (docs/screens.md).
        module.addExport("load", ff.newFunction([this](double mode, double callback) {
            return callback_load(word(mode), word(callback));
        }));
        module.addExport("store", ff.newFunction([this](jac::Object argument, double mode, double callback) {
            callback_store(argument, word(mode), word(callback));
        }));
        m_method = ff.addVariadic([this](const std::vector<jac::Value>& arguments) {
            return method(m_seat.machine().context().state()->data, arguments);
        });
        // A capture's value, a device id's whole 6 bytes too, exact in a double.
        module.addExport("capture", ff.newFunction([this](double code, double element) {
            return static_cast<double>(capture(word(code), word(element)));
        }));
        // Rules read only the time their event recorded, never a live clock, so replay cannot flip.
        module.addExport("eventTime", ff.newFunction([this] { return static_cast<double>(event_time()); }));
        // active(type, tests): how many timeline events of `type` are underway where the rule runs, or the device
        // adapter reads, whose data pass `tests`, triples of a byte offset, a width and the value there
        // (docs/rules.md#lasting-events). A rule reads what its device's records made, so replay gives the same.
        module.addExport("active", ff.newFunction([this](double type, jac::Array tests) {
            return static_cast<double>(active(word(type), tests));
        }));
        // Device ids that are not recorded (docs/storage.md): the device's own, and in a
        // transaction's rules the other side's; 6-byte ids, exact in a double.
        module.addExport("self", ff.newFunction([this] { return static_cast<double>(m_context.owner_identity); }));
        module.addExport("counterpart",
                         ff.newFunction([this] { return static_cast<double>(m_context.counterpart); }));
        // Device adapters, input and renderer, read the device's game time, as part of their read-only snapshot.
        module.addExport("gameTime", ff.newFunction([this] {
            return static_cast<double>(game_time());
        }));
        // set(code, value), a scalar field. With `op`, container `code`: append `value` (0), pop (1), clear (2), or set
        // element `at` to `value` (3). Writes compose on the staged state in order; one that does not apply fails the
        // action. Shared value `code` (docs/full-root.md): change it by `value` (4), or by as much down (5).
        module.addExport("set", ff.newFunction([this](double code, double value, jac::Value op, jac::Value at) {
            const auto index = word(code);
            if (op.isUndefined())
                return set(index, id(value));

            const auto kind = word(op.to<double>());

            if (kind == 6)
                return set(index, id(value), true);

            if (kind >= 4)
                return share(index, value, kind == 5);

            container_write(index, kind, id(value), kind == 3 ? word(at.to<double>()) : 0);
        }));
        module.addExport("add", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            set(index, std::uint64_t{old} + amount);
        }));
        module.addExport("subtract", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            if (amount > old && !clamps(index)) {
                m_valid = false;
                return;
            }

            set(index, amount > old ? 0 : old - amount);
        }));
        // Stops at the declared minimum: a result in the units open transactions reserve fails the action.
        module.addExport("subtractClamped", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            const auto min = m_fields[index].field.bounds.min;
            set(index, old <= min || amount >= old - min ? min : old - amount);
        }));
        // Stops at the declared maximum: a result in the room open transactions reserve fails the action.
        module.addExport("addClamped", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            const auto max = m_fields[index].field.bounds.max;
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
        // Partial-root runtime: the responder's answer of transaction `type`, its entries in order.
        module.addExport("reply", ff.newFunction([this](double type, jac::Array values) {
            reply(word(type), values);
        }));
    }

    /// How many timeline events of `type` are underway (`m_ongoing`), started, whose data pass `tests` (`active`).
    std::uint32_t active(std::uint32_t type, jac::Array& tests) const {
        if (!m_ongoing)
            return 0;

        const auto count = static_cast<std::size_t>(tests.length());

        if (count % 3 != 0)
            throw std::runtime_error("invalid active() tests");

        std::vector<std::uint64_t> words(count);

        for (std::size_t i = 0; i < count; ++i)
            words[i] = id(tests.get<double>(static_cast<std::uint32_t>(i)));

        std::uint32_t out = 0;

        for (const auto& event : *m_ongoing) {
            if (!event.started || event.type != type)
                continue;

            bool passes = true;

            for (std::size_t i = 0; passes && i < count; i += 3) {
                const auto offset = words[i], width = words[i + 1];

                if (width == 0 || width > 8 || offset + width > event.data.size())
                    throw std::runtime_error("invalid active() test");

                std::uint64_t value = 0;

                for (std::size_t byte = 0; byte < width; ++byte)
                    value |= std::uint64_t{event.data[offset + byte]} << (8 * byte);

                passes = value == words[i + 2];
            }

            out += passes ? 1 : 0;
        }

        return out;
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

    /**
     * A transaction the running event starts, its data and then its offer, each checked against the side's ranges: an
     * entry outside its range fails the event.
     */
    void start(std::uint32_t type, DeviceId owner, jac::Array data) {
        if (!m_mutable || !m_effects || m_events[m_entry].entry != Entry::Event)
            throw std::runtime_error("a transaction starts only in a partial-root runtime event's action");

        const auto* side = transaction(type, TransactionRole::Initiator);

        if (!side || data.length() != std::size_t{side->data_count} + side->offer_count)
            throw std::runtime_error("undeclared transaction or wrong data length");

        std::array<std::uint8_t, device_limits::transaction_data_bytes + device_limits::transaction_message_bytes>
            bytes{};
        detail::PacketWriter writer(bytes);

        for (std::uint32_t i = 0; i < side->data_count + side->offer_count; ++i) {
            const auto value = word(data.get<double>(i));
            const auto range = *side->word(i + 1);
            m_valid =
                m_valid && value >= range.min && value <= range.max && writer.value(value, value_width(range.max));
        }

        if (m_valid)
            m_effects->start(type, owner, *writer.written(), event_time());
    }

    /// The answer the running `Entry::Answer` makes, each entry checked against its range: one outside fails it.
    void reply(std::uint32_t type, jac::Array values) {
        if (!m_effects || m_entry == no_entry || m_events[m_entry].entry != Entry::Answer)
            throw std::runtime_error("an answer is made only by a responder's answer entry");

        const auto* side = transaction(type, TransactionRole::Responder);

        if (!side || values.length() != side->answer_count)
            throw std::runtime_error("undeclared transaction or wrong answer length");

        std::array<std::uint8_t, device_limits::transaction_message_bytes> bytes{};
        detail::PacketWriter writer(bytes);

        for (std::uint32_t i = 0; i < side->answer_count; ++i) {
            const auto value = word(values.get<double>(i));
            m_valid = m_valid && value >= side->answer[i].min && value <= side->answer[i].max &&
                      writer.value(value, value_width(side->answer[i].max));
        }

        if (m_valid)
            m_effects->reply(type, *writer.written());
    }

    /// A partial-root runtime LVar descriptor; `own` keeps this class's components, `width` bytes a slot, in its state
    /// at the offset `place` gave `definition`.
    Lvar lvar(LvarKind kind, std::uint32_t slots, bool own, const Definition& definition, std::uint32_t width) {
        // A local monotonic field has one writer, this class, so it is its own only component.
        if (slots == 0 || slots > device_limits::entries || (!definition.external && (slots > 1 || !own)))
            throw std::runtime_error("invalid LVar descriptor");

        Lvar out{.kind = kind, .slots = static_cast<std::uint16_t>(slots)};

        // Frames index a class's values, its scalar fields and then its components.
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

    /// The most bytes of an entry's values: a full root's payload after its code and mark, or a partial root's record.
    std::size_t capacity() const {
        return m_abi == partial_abi ? max_record_bytes : device_limits::payload_bytes - 2;
    }

    /// Add a capture to the last entry; a recorded one takes the bytes right after the entry's previous ones.
    void define_capture(RandomCapture capture) {
        auto& operation = m_events[m_entry_count - 1];
        const auto bytes = std::size_t{capture.count} * capture.width();

        if (m_capture_count == Captures || capture.code == 0 || capture.count == 0 ||
            capture.count > (capture.recorded ? max_record_bytes : 64) || capture.min > capture.max ||
            (!capture.recorded && (operation.entry != Entry::Event || capture.max > 0xffff'ffffu)) ||
            (capture.recorded && (operation.input_bytes + bytes > capacity() ||
                                  operation.stable.authorization != Authorization::None)))
            throw std::runtime_error("invalid capture descriptor");

        for (const auto& previous : captures(operation)) {
            if (previous.code == capture.code)
                throw std::runtime_error("duplicate capture code");
        }

        if (capture.recorded) {
            capture.offset = operation.input_bytes;
            operation.input_bytes += static_cast<std::uint16_t>(bytes);
        }

        m_captures[m_capture_count++] = capture;
        ++operation.capture_count;
    }

    /// Bytes of the data of request (`Entry::Request`) or timeline event (`Entry::Reaction`) `type` as this class
    /// registered it, or nothing if it registered no layout for it.
    std::optional<std::size_t> message_bytes(Entry entry, std::uint32_t type) const {
        std::optional<std::size_t> bytes;

        for (std::size_t i = 0; i < m_layout_count; ++i) {
            if (m_layouts[i].entry == entry && m_layouts[i].type == type)
                bytes = bytes.value_or(0) + std::size_t{m_layouts[i].count} * value_width(m_layouts[i].max);
        }

        return bytes;
    }

  public:
    /// Timeline event `type`, if it lasts (docs/sessions.md#lasting-events).
    std::optional<Lasting> lasting(std::uint32_t type) const {
        for (std::size_t i = 0; i < m_lasting_count; ++i) {
            if (m_lasting[i].type == type)
                return m_lasting[i];
        }

        return std::nullopt;
    }

    /// A lasting event's length in ms of game time, from its `data`.
    std::uint32_t lasting_ms(const Lasting& lasting, std::span<const std::uint8_t> data) const {
        if (lasting.length.offset + lasting.length.width > data.size())
            return 0;

        return static_cast<std::uint32_t>(std::min<std::uint64_t>(load_value(data, lasting.length) * 1000, UINT32_MAX));
    }

    /// Whether `type` is the end of a lasting timeline event.
    bool lasting_end(std::uint32_t type) const {
        for (std::size_t i = 0; i < m_lasting_count; ++i) {
            if (m_lasting[i].end == type)
                return true;
        }

        return false;
    }

  private:
    /// Whether this full-game class knows timeline events, so that its state keeps the hidden timeline event word.
    bool has_timeline_events() const {
        return m_abi == bayou_abi && std::any_of(m_layouts.begin(), m_layouts.begin() + m_layout_count,
                                                 [](const Layout& layout) { return layout.entry == Entry::Reaction; });
    }

    static PayloadMark mark(const Payload& payload) {
        return static_cast<PayloadMark>(payload[1]);
    }

    /// The u16 number of a timeline event mark.
    static std::uint32_t number(const Payload& payload) {
        return static_cast<std::uint32_t>(load_value(payload, {.offset = 2, .width = 2}));
    }

    /// Whether a timeline event mark names a timeline event this class knows, a number, and nothing else.
    bool valid_timeline_event(const Payload& payload) const {
        return message_bytes(Entry::Reaction, payload[0]) && number(payload) != 0 &&
               std::all_of(payload.begin() + 4, payload.end(), [](std::uint8_t byte) { return byte == 0; });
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

    /// Bytes of an entry's recorded values: its inputs, then its game time if timed.
    static std::size_t values_bytes(const Event& event) {
        return std::size_t{event.input_bytes} + (event.timed ? 4 : 0);
    }

    /// Where the event translation function's input `index` lies among `event`'s recorded values.
    Placement input_placement(const Event& event, std::size_t index) const {
        for (const auto& descriptor : captures(event)) {
            if (!descriptor.recorded)
                continue;

            if (index < descriptor.count)
                return descriptor.at(static_cast<std::uint32_t>(index));

            index -= descriptor.count;
        }

        throw std::runtime_error("invalid event payload from the event translation function");
    }

    /// Whether `values` are exactly an entry's recorded values, its inputs in their ranges.
    bool valid_values(const Event& event, std::span<const std::uint8_t> values) const {
        return values.size() == values_bytes(event) && valid_inputs(event, values);
    }

    /// Whether the recorded inputs at the front of `values` are in their declared ranges.
    bool valid_inputs(const Event& event, std::span<const std::uint8_t> values) const {
        for (const auto& descriptor : captures(event)) {
            for (std::uint32_t i = 0; descriptor.recorded && i < descriptor.count; ++i) {
                const auto value = load_value(values, descriptor.at(i));
                if (value < descriptor.min || value > descriptor.max)
                    return false;
            }
        }

        return true;
    }

    /**
     * Complete event `code`'s record in `out`, whose front holds the event translation function's values: the device's
     * reads after them, then its game time if timed. Nothing if a value is out of its range.
     */
    std::optional<Call> complete(std::uint32_t code, const State& state, std::uint32_t game_time, const Reads& reads,
                                 RecordBytes out) const {
        const auto& event = m_events[code - 1];

        if (!record_values(event, out, state, game_time, reads))
            return std::nullopt;

        if (event.timed)
            store_value(out, {.offset = event.input_bytes, .width = 4}, game_time);

        const auto values = out.first(values_bytes(event));
        if (!valid_inputs(event, values))
            return std::nullopt;

        return Call{.entry = Entry::Event, .code = code, .values = values};
    }

    /**
     * Bayou event `code`, made by the device rather than its event translation function: its reads from `reads` and
     * its game time, if timed. Nothing if a value is out of its range, or the event reads and there is no `reads`.
     */
    std::optional<Payload> made(std::uint32_t code, const State& state, std::uint32_t game_time,
                                const Reads* reads) const {
        const auto& event = m_events[code - 1];
        Payload payload{static_cast<std::uint8_t>(code)};

        if ((event.observed_bytes && !reads) || !record_reads(event, payload, state, game_time, reads))
            return std::nullopt;

        payload = record_time(payload, game_time);
        return valid_payload(payload) ? std::optional(payload) : std::nullopt;
    }

    /// A Bayou event's reads, written after its inputs from `reads`; false if one does not fit its width. Without
    /// `reads` an event that reads nothing is still made, and one that reads is refused.
    bool record_reads(const Event& event, Payload& payload, const State& state, std::uint32_t game_time,
                      const Reads* reads) const {
        if (!event.observed_bytes)
            return true;

        if (!reads)
            throw std::runtime_error("an event that reads needs what this device heard");

        return record_values(event, std::span(payload).subspan(2), state, game_time, *reads);
    }

    /**
     * Records `event`'s reads in `values` in registration order, a binding before the values it reads, a read before
     * the time it was heard; `values` hold the inputs before them. False if one does not fit its width.
     */
    bool record_values(const Event& event, std::span<std::uint8_t> values, const State& state, std::uint32_t game_time,
                       const Reads& reads) const {
        for (std::size_t i = 0; i < m_observation_count; ++i) {
            const auto& observation = m_observations[i];
            if (observation.capture >= event.capture_begin &&
                observation.capture < event.capture_begin + event.capture_count &&
                !store_value(values, m_captures[observation.capture].at(0),
                             recorded(event, observation, state, game_time, reads, values)))
                return false;
        }

        return true;
    }

    /// The value a device records for one read of `event`; `values` hold the values recorded before it.
    std::uint64_t recorded(const Event& event, const Read& observation, const State& state, std::uint32_t game_time,
                           const Reads& reads, std::span<const std::uint8_t> values) const {
        const auto& descriptor = m_captures[observation.capture];

        switch (observation.kind) {
        case Observation::Environment:
            return reads.lvar(observation.code,
                              observation.slot_field ? value(state, observation.slot_field - 1u) : observation.slot);
        case Observation::NeighborhoodMax:
        case Observation::NeighborhoodSum:
        case Observation::NeighborhoodCount:
            // With nobody, a max is the field's minimum.
            return std::clamp<std::uint64_t>(reads.neighborhood(observation.kind, observation.code, query(observation)),
                                             descriptor.min, descriptor.max);
        case Observation::Neighbor:
            return reads.neighbor(query(observation));
        case Observation::NeighborValue: {
            // A device id field's none (0) for no neighbor, a number field's minimum; a value past the range is cut.
            const auto owner = bound(event, observation.slot, values);
            const auto value = owner ? reads.neighbor_value(owner, observation.code, descriptor.min) : descriptor.min;
            return std::min(value, descriptor.max);
        }
        case Observation::Physical:
            return reads.physical(observation.code);
        case Observation::Global: {
            // An entry of a `keyed` or `indexed` value may be picked by a param: its index adds to the first entry's.
            const auto entry = observation.slot_field ? value(state, observation.slot_field - 1u) : 0u;
            const auto shown = reads.shared(static_cast<std::uint32_t>(observation.code + entry));
            return shown ? static_cast<std::uint32_t>(*shown) : descriptor.min;
        }
        case Observation::Heard:
            break;
        }

        // When the value of another read was heard: a binding's neighbor, or the one heard longest ago of those an
        // aggregate covers. With nobody, and never later than, the event's own game time.
        const auto& timed = *read_of(event, observation.slot);
        const auto owner = timed.kind == Observation::Neighbor ? bound(event, observation.slot, values) : DeviceId{0};
        const auto heard = timed.kind == Observation::Neighbor ? (owner ? reads.heard(owner) : std::nullopt)
                                                               : reads.heard(timed.kind, timed.code, query(timed));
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

    /// The 6-byte id that `event`'s binding with capture code `capture` recorded in `values`.
    DeviceId bound(const Event& event, std::uint32_t capture, std::span<const std::uint8_t> values) const {
        return load_value(values, m_captures[read_of(event, capture)->capture].at(0));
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

    /// Whether a read is over every neighbor of a class in its range.
    static constexpr bool aggregates(Observation kind) {
        return kind == Observation::NeighborhoodMax || kind == Observation::NeighborhoodSum ||
               kind == Observation::NeighborhoodCount;
    }

    /// The neighbors a binding chooses from, or an aggregate covers.
    NeighborQuery query(const Read& read) const {
        const auto field = read.kind == Observation::NeighborhoodMax || read.kind == Observation::NeighborhoodSum;
        return {.binding = read.capture,
                .class_index = field ? (read.code >> 16) - 1 : read.code,
                .range = static_cast<std::uint8_t>(read.slot),
                .where = std::span(m_conditions).subspan(read.where_begin, read.where_count)};
    }

    /**
     * Whether a read of `kind` with capture range `min` through `max`, `field` and `slot` may be the next of
     * `operation`: a binding or an aggregate has a range of at most far, and a binding reads 0 when none is bound (an `onEnter` or `onLeave`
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
        case Observation::NeighborhoodMax:
        case Observation::NeighborhoodSum:
            return slot <= 2 && field >> 16 != 0;
        case Observation::NeighborhoodCount:
            return slot <= 2;
        case Observation::NeighborValue: {
            const auto* binding = read_of(operation, slot);
            return binding && binding->kind == Observation::Neighbor;
        }
        case Observation::Heard: {
            const auto* timed = read_of(operation, slot);
            return timed && (timed->kind == Observation::Neighbor || aggregates(timed->kind));
        }
        default:
            return true;
        }
    }

    /// Whether a Bayou payload is a valid event: its recorded values in their ranges, the rest zero.
    bool valid_payload(const Payload& payload) const {
        if (m_abi != bayou_abi || payload[0] == 0 || payload[0] > m_event_count || mark(payload) != PayloadMark::Event)
            return false;

        const auto& event = m_events[payload[0] - 1];
        const auto values = std::span(payload).subspan(2);
        const auto end = values_bytes(event) + (creates(event) ? 4 : 0);

        return valid_inputs(event, values) &&
               std::all_of(values.begin() + static_cast<std::ptrdiff_t>(end), values.end(),
                           [](std::uint8_t byte) { return byte == 0; });
    }

    /// Whether `event` records its creation time: every event of a Bayou history but a reaction, which applies a
    /// timeline event and is not local input, and a stable one, whose effect counts however late (docs/sessions.md);
    /// a pause never skips either.
    bool creates(const Event& event) const {
        return m_creation && creates_when_recording(event);
    }

    static bool creates_when_recording(const Event& event) {
        return event.entry == Entry::Event && event.stable.authorization == Authorization::None;
    }

    /// Where a valid timed event's game time lies in its payload.
    std::uint16_t time_offset(const Payload& payload) const {
        return 2 + m_events[payload[0] - 1].input_bytes;
    }

    /// Where a valid event's creation time lies in its payload, in a game that records it.
    std::optional<std::uint16_t> creation_offset(const Payload& payload) const {
        if (!m_creation || !valid_payload(payload) || !creates(m_events[payload[0] - 1]))
            return std::nullopt;

        return static_cast<std::uint16_t>(2 + values_bytes(m_events[payload[0] - 1]));
    }

    std::uint32_t event_time() const {
        if (m_entry == no_entry)
            throw std::runtime_error("event time outside event");

        const auto& event = m_events[m_entry];
        if (!event.timed)
            throw std::runtime_error("event does not record its time");

        return static_cast<std::uint32_t>(load_value(m_values, {.offset = event.input_bytes, .width = 4}));
    }

    /// Field `index` as the running event's writes left it, for its arithmetic.
    std::uint32_t read(std::uint32_t index) const {
        if (!m_state || index >= m_field_count)
            throw std::runtime_error("field read outside invocation or bounds");

        return value(*m_state, index);
    }

    /**
     * A field of `from` (the state before the event, or as its writes left it): scalar field `code`, or with `op`
     * container `code`'s size (0), element `at` (1), last element (2) or whether it holds `at` (3). Past its size a
     * rule's read invalidates the rule (a guard is false, an action fails) and reads 0, a device adapter's reads
     * undefined (docs/storage.md). Op 4: whether the rule is valid, which it then is again, for a
     * guard that `runtime-game.ts` evaluates within an action. Op 5 or 7, in a test of at least or at most: shared value
     * `code` as the device shows it, or NaN in replay, which no comparison holds for. Op 6: field `code` as the rule's
     * actions so far left it. Op 8 or 9, a postcondition after the action: that shared value must be at least or at most
     * `at` as the rule's changes leave it, or the rule is invalid.
     */
    jac::Value field_read(const State* from, double code, jac::Value op, jac::Value at) {
        const auto context = m_seat.machine().context();
        const auto index = word(code);
        if (op.isUndefined()) {
            if (!from || index >= m_field_count)
                throw std::runtime_error("field read outside invocation or bounds");

            return jac::Value::from(context, static_cast<double>(load_value(*from, placement(index))));
        }

        // What the rule's actions so far left in the field.
        if (word(op.to<double>()) == 6) {
            if (!m_state || index >= m_field_count)
                throw std::runtime_error("field read outside invocation or bounds");

            return jac::Value::from(context, static_cast<double>(load_value(*m_state, placement(index))));
        }

        if (const auto kind = word(op.to<double>()); kind == 5 || kind >= 7) {
            const auto least = kind == 5 || kind == 8, after = kind >= 8;
            // The values are whole numbers, a bound need not be.
            const auto bound = at.isUndefined() ? 0.0 : least ? std::ceil(at.to<double>()) : std::floor(at.to<double>());

            if (m_effects && !at.isUndefined())
                m_effects->test({.operation = after ? least ? shared::Operation::AtLeastAfter : shared::Operation::AtMostAfter
                                              : least ? shared::Operation::AtLeast
                                                      : shared::Operation::AtMost,
                                 .slot = static_cast<std::uint8_t>(index),
                                 .amount = static_cast<std::int32_t>(std::clamp(bound, -0x1p31, 0x1p31 - 1))});

            auto value = shown(index);

            if (after && value) {
                for (const auto& part : m_shares) {
                    if (part.slot == index)
                        value = shared::Effect::of(m_shared[index], part.operation, part.amount)
                                    .apply(static_cast<std::int32_t>(*value));
                }

                m_valid = m_valid && (least ? *value >= bound : *value <= bound);
            }

            return jac::Value::from(context, value.value_or(std::numeric_limits<double>::quiet_NaN()));
        }

        if (!from || index >= m_containers.size())
            throw std::runtime_error("container read outside invocation or bounds");

        const auto& layout = m_containers[index];
        const auto count = container::size(*from, layout);
        const auto kind = word(op.to<double>());
        if (kind == 0)
            return jac::Value::from(context, static_cast<double>(count));

        if (kind == 4)
            return jac::Value::from(context, std::exchange(m_valid, true));

        if (kind == 3)
            return jac::Value::from(context, container::has(*from, layout, id(at.to<double>())));

        const std::size_t element = kind == 1 ? word(at.to<double>()) : count - 1;
        if (element < count)
            return jac::Value::from(context, static_cast<double>(container::element(*from, layout, element)));

        if (m_entry == no_entry)
            return jac::Value::undefined(context);

        m_valid = false;
        return jac::Value::from(context, 0.0);
    }

    /// Changes container `index`: append `value` (0), pop (1), clear (2), or set element `at` to `value` (3).
    void container_write(std::uint32_t index, std::uint32_t kind, std::uint64_t value, std::uint32_t at) {
        if (!m_mutable || !m_state || index >= m_containers.size())
            throw std::runtime_error("container mutation outside action or bounds");

        const auto& layout = m_containers[index];
        const Write write{.kind = kind == 0   ? Write::Kind::Append
                                  : kind == 1 ? Write::Kind::Pop
                                  : kind == 2 ? Write::Kind::Clear
                                              : Write::Kind::Put,
                          .target = static_cast<std::uint8_t>(index),
                          .at = static_cast<std::uint8_t>(kind == 3 ? at : 0),
                          .value = kind == 0 || kind == 3 ? value : 0};

        if (kind == 2)
            container::clear(*m_state, layout);
        else if (!(kind == 0   ? container::append(*m_state, layout, value)
                   : kind == 1 ? container::pop(*m_state, layout)
                               : container::put(*m_state, layout, at, value)))
            m_valid = false;

        if (m_valid && m_effects)
            m_effects->wrote(write);
    }

    /// Words of a line of the callback table (`m_callbacks`), or of another list.
    class Words {
      public:
        explicit Words(std::string_view text, char separator = '\t') : m_rest(text), m_separator(separator) {}

        bool done() const {
            return m_done;
        }

        std::string next() {
            if (m_done)
                throw std::runtime_error("invalid callback table");

            const auto end = m_rest.find(m_separator);
            std::string out(m_rest.substr(0, end));
            m_done = end == std::string_view::npos;
            m_rest.remove_prefix(m_done ? m_rest.size() : end + 1);
            return out;
        }

        std::uint64_t number() {
            const auto text = next();
            std::uint64_t out = 0;
            if (const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
                error != std::errc{} || end != text.data() + text.size())
                throw std::runtime_error("invalid callback table");

            return out;
        }

        std::uint32_t index() {
            return static_cast<std::uint32_t>(number());
        }

        void skip(std::size_t words) {
            while (words-- > 0)
                next();
        }

      private:
        std::string_view m_rest;
        char m_separator;
        bool m_done = false;
    };

    /// The lines of `table` whose first word is `kind`, each without it, until `visit(line)` is true.
    template <class Visit> static void table_lines(std::string_view table, std::string_view kind, Visit visit) {
        while (!table.empty()) {
            const auto line = table.substr(0, table.find('\n'));
            table.remove_prefix(std::min(line.size() + 1, table.size()));

            if (line.size() > kind.size() && line[kind.size()] == '\t' && line.starts_with(kind) &&
                visit(Words(line.substr(kind.size() + 1))))
                return;
        }
    }

    /// The lines of the callback table that begin with `kind`, until `visit(line)` is true.
    template <class Visit> void callback_lines(char kind, Visit visit) const {
        table_lines(m_callbacks, std::string_view(&kind, 1), visit);
    }

    /// Line `number` of those that begin with `kind`.
    Words callback_line(char kind, std::uint32_t number) const {
        std::optional<Words> found;
        callback_lines(kind, [&](const Words& line) {
            if (number-- == 0)
                found = line;

            return found.has_value();
        });

        if (!found)
            throw std::runtime_error("no such callback");

        return *found;
    }

    JSValue checked(JSValue value) const {
        if (JS_IsException(value))
            throw m_seat.machine().context().getException();

        return value;
    }

    /// Sets a property, straight in the engine, as a callback takes many; `value` is used before anything else allocates.
    void js_set(const jac::Value& object, const std::string& name, JSValue value) const {
        checked(JS_SetPropertyStr(m_seat.machine().context().get(), object.getVal(), name.c_str(), value));
    }

    JSValue js_number(double value) const {
        return checked(JS_NewFloat64(m_seat.machine().context().get(), value));
    }

    static constexpr std::uint32_t member_flag = 1, member_lvar = 2, member_container = 4, member_literal = 6, member_kinds = 8;
    // runtime-game.ts `transactionMode`, `guardMode`, `noLvarMode`, `rootMode`
    static constexpr std::uint32_t transaction_mode = 1, guard_mode = 2, no_lvar_mode = 4, root_mode = 8;

    /// What the objects the runtime makes for the game's JS can do: a container's object, in the order of
    /// `container_methods`, a callback's api, and a device adapter's.
    enum class Method : std::uint32_t {
        Size, At, Last, Has, Append, Pop, Clear, Set,
        Message, Schedule, Cancel, Change, Contribute, Read, Time,
        Number, Flag, GameTime, Event, Sense, LvarNumber, LvarFlag, Shared, Scheduled, Due, GameLeft,
        Paused, Provisioning, GuestOn, EntryGet, Entries, KeyName
    };
    static_assert(static_cast<std::uint32_t>(Method::KeyName) < 32, "a method takes the low 5 bits of a function's magic");
    static constexpr std::array container_methods{"size", "at", "last", "has", "append", "pop", "clear", "set"};
    /// An adapter's read of an LVar's entry: its slot above the target index, in the `of` of `native_method`. A class has
    /// at most 32 LVars (5 bits) and an entry at most 16 slots, so `of` stays within the 16-bit magic of a JS function.
    static constexpr std::uint32_t lvar_slot_shift = 5;
    /// An adapter's read of a shared Flag: a bit above its slot, in the `of` of `native_method`, so that it reads as a
    /// boolean. A shared value's slot is a byte (`shared::Write`), and `of` stays within the function's magic.
    static constexpr std::uint32_t shared_flag = 1u << 8;

    /// A JS function that runs `method` of container, field, event, LVar or effect `of`.
    jac::Function native_method(Method method, std::uint32_t of = 0) {
        return jac::FunctionFactory(m_seat.machine().context()).make(m_method, static_cast<std::uint32_t>(method) | of << 5);
    }

    /// Leaves the device adapter only what it may use: the logic keeps the module's
    /// object (`runtime-game.ts`), and a device adapter that changed it would change the logic. `active` is what the
    /// shim's `game.lasting.<name>.active` asks (adapter-core.ts).
    void adapter_module() {
        m_seat.restrict("tet-bayou", {"game", "adapter", "renderer", "poller", "read", "gameTime", "active"});
    }

    /**
     * A device adapter's `game`. `tables` is what adapter-core.ts `tableText` writes, only what the adapter reads: lines
     * of tab-separated words, an event's `events`, its name and code; the device's state in the groups of the rules,
     * `local`, `neighborhood` or `global`, a name, an index and its kind (`adapter_value`); `params` the same, and for a
     * `setup.key` param of setup names its list's setup key; a `keyed` or `indexed` value of the game's `entries`, its
     * name, room, list's setup key (0: none) and fixed names, then `entry` for each field (its value, name, index and
     * kind) and `named` for each fixed name read as a property; `scheduled`, an event's name and the field of its due
     * time; and `physical`, then the names of the physical fields.
     */
    jac::Value adapter_game(const std::string& tables) {
        const auto context = m_seat.machine().context();
        const auto game = jac::Object::create(context);
        const auto state = jac::Object::create(context);
        js_set(game, "state", state.getVal());

        const auto events = jac::Object::create(context);
        js_set(game, "events", events.getVal());
        table_lines(tables, "events", [&](Words line) {
            const auto name = line.next();
            events.set(name, native_method(Method::Event, line.index()));
            return false;
        });

        // A group only if the adapter reads something of it.
        std::array<std::optional<jac::Object>, adapter_groups.size()> groups;
        const auto group = [&](std::size_t at) -> const jac::Object& {
            if (!groups[at]) {
                groups[at] = jac::Object::create(context);
                js_set(state, adapter_groups[at], groups[at]->getVal());
            }

            return *groups[at];
        };

        for (std::size_t at = 0; at < adapter_groups.size(); ++at) {
            table_lines(tables, adapter_groups[at], [&](Words line) {
                const auto name = line.next();
                const auto index = line.index();
                group(at).set(name, adapter_value(index, line.index()));
                return false;
            });
        }

        const auto params = jac::Object::create(context);
        js_set(game, "params", params.getVal());
        table_lines(tables, "params", [&](Words line) {
            const auto name = line.next();
            const auto index = line.index();
            const auto value = adapter_value(index, line.index());

            // A `setup.key` param of setup names also gives its name.
            if (!line.done()) {
                m_key_params.emplace_back(index, line.index());
                value.set("name", native_method(Method::KeyName, static_cast<std::uint32_t>(m_key_params.size() - 1)));
            }

            params.set(name, value);
            return false;
        });

        std::vector<jac::Object> values;
        table_lines(tables, "entries", [&](Words line) {
            auto& entries = m_entries.emplace_back(AdapterEntries{.name = line.next()});
            entries.room = line.index();
            entries.list = line.index();

            while (!line.done())
                entries.fixed.push_back(line.next());

            const auto of = static_cast<std::uint32_t>(m_entries.size() - 1);
            const auto& value = values.emplace_back(jac::Object::create(context));
            value.set("get", native_method(Method::EntryGet, of));
            value.set("entries", native_method(Method::Entries, of));
            group(2).set(entries.name, value);
            return false;
        });

        table_lines(tables, "entry", [&](Words line) {
            auto& entries = adapter_entries(line.next());
            auto field = line.next();
            const auto index = line.index();
            entries.fields.push_back({std::move(field), index, line.index()});
            return false;
        });

        table_lines(tables, "named", [&](Words line) {
            const auto& entries = adapter_entries(line.next());
            const auto name = line.next();
            const auto found = std::ranges::find(entries.fixed, name);
            const auto of = static_cast<std::uint32_t>(&entries - m_entries.data());
            values.at(of).set(name, entry_object(of, static_cast<std::uint32_t>(found - entries.fixed.begin())));
            return false;
        });

        table_lines(tables, "scheduled", [&](Words line) {
            auto name = line.next();
            m_scheduled.emplace_back(std::move(name), line.index());
            return false;
        });

        if (!m_scheduled.empty())
            js_set(game, "scheduled", native_method(Method::Scheduled).getVal());

        // The lasting timeline events the adapter reads: each one's type and the place of each of its data's fields,
        // which the shim's `active(where)` tests (docs/screens.md).
        std::optional<jac::Object> lasting;
        table_lines(tables, "lasting", [&](Words line) {
            if (!lasting) {
                lasting = jac::Object::create(context);
                js_set(game, "lasting", lasting->getVal());
            }

            const auto name = line.next();
            const auto event = jac::Object::create(context);
            event.set("type", jac::Value::from(context, static_cast<double>(line.index())));
            const auto fields = jac::Object::create(context);

            while (!line.done()) {
                const auto field = line.next();
                const auto place = jac::Object::create(context);
                place.set("offset", jac::Value::from(context, static_cast<double>(line.index())));
                place.set("width", jac::Value::from(context, static_cast<double>(line.index())));
                fields.set(field, place);
            }

            event.set("fields", fields);
            lasting->set(name, event);
            return false;
        });

        js_set(game, "time", value_object(Method::GameTime).getVal());
        js_set(game, "left", value_object(Method::GameLeft).getVal());
        js_set(game, "paused", value_object(Method::Paused).getVal());
        js_set(game, "provisioning", value_object(Method::Provisioning).getVal());
        js_set(game, "guest", value_object(Method::GuestOn).getVal());
        return game;
    }

    /// The groups of a device adapter's `game.state`, as the rules name them.
    static constexpr std::array adapter_groups{"local", "neighborhood", "global"};

    /**
     * What an adapter reads of value `index` of `kind`: a field's number (0) or Flag (1), a container (2), an LVar's
     * number (3) or Flag (4), its slot `slot`, or a shared value's number (5) or Flag (6), `slot` slots after `index`.
     * Flags read as booleans.
     */
    jac::Object adapter_value(std::uint32_t index, std::uint32_t kind, std::uint32_t slot = 0) {
        constexpr std::array kinds{Method::Number,     Method::Flag,     Method::Size,  Method::LvarNumber,
                                   Method::LvarFlag,   Method::Shared,   Method::Shared};
        const auto method = kinds.at(kind);

        if (kind == 6)
            return value_object(method, (index + slot) | shared_flag);

        if (method == Method::Size)
            return container_object(index, false);

        // An entry of a `keyed` or `indexed` LVar names its slot above the target index: both share `of`.
        const auto lvar = method == Method::LvarNumber || method == Method::LvarFlag;
        return value_object(method, method == Method::Shared ? index + slot : lvar ? index | slot << lvar_slot_shift : index);
    }

    AdapterEntries& adapter_entries(const std::string& name) {
        const auto found = std::ranges::find(m_entries, name, &AdapterEntries::name);
        if (found == m_entries.end())
            throw std::runtime_error("invalid adapter table");

        return *found;
    }

    /// The setup's names of list `list`, if the device was given them (`setup_names`).
    const std::vector<std::string>* setup_list(std::uint32_t list) const {
        const auto found = std::ranges::find(m_setup_names, list, &std::pair<std::uint32_t, std::vector<std::string>>::first);
        return found == m_setup_names.end() ? nullptr : &found->second;
    }

    /// How many entries value `entries` has: its fixed names, the setup's names of its list, or its room.
    std::uint32_t entry_count(const AdapterEntries& entries) const {
        if (!entries.fixed.empty())
            return static_cast<std::uint32_t>(entries.fixed.size());

        const auto* names = entries.list ? setup_list(entries.list) : nullptr;
        return names ? std::min(static_cast<std::uint32_t>(names->size()), entries.room) : entries.room;
    }

    /// The name of entry `slot`: a fixed one, the setup's, or for an `indexed` value its index.
    std::string entry_name(const AdapterEntries& entries, std::uint32_t slot) const {
        if (!entries.fixed.empty())
            return entries.fixed.at(slot);

        const auto* names = entries.list ? setup_list(entries.list) : nullptr;
        return names ? names->at(slot) : std::to_string(slot);
    }

    /// The entry `key` names, by its place or its name.
    std::uint32_t entry_slot(const AdapterEntries& entries, const jac::Value& key) const {
        const auto count = entry_count(entries);

        if (key.isNumber()) {
            const auto at = key.template to<double>();
            if (at >= 0 && at < count && std::floor(at) == at)
                return static_cast<std::uint32_t>(at);
        } else if (key.isString()) {
            const auto name = key.toString();
            for (std::uint32_t slot = 0; slot < count; ++slot) {
                if (entry_name(entries, slot) == name)
                    return slot;
            }
        }

        throw std::runtime_error("no entry " + key.toString() + " of " + entries.name);
    }

    /// Entry `slot` of value `of`: an object of its fields.
    jac::Object entry_object(std::uint32_t of, std::uint32_t slot) {
        const auto out = jac::Object::create(m_seat.machine().context());

        for (const auto& [name, index, kind] : m_entries.at(of).fields)
            out.set(name, adapter_value(index, kind, slot));

        return out;
    }

    /// `entries()` of value `of`: `{ name, index, value }` of each entry, in order.
    jac::Array entry_list(std::uint32_t of) {
        const auto context = m_seat.machine().context();
        const auto out = jac::Array::create(context);
        const auto& entries = m_entries.at(of);

        for (std::uint32_t slot = 0; slot < entry_count(entries); ++slot) {
            const auto item = jac::Object::create(context);
            item.set("name", entry_name(entries, slot));
            item.set("index", static_cast<double>(slot));
            item.set("value", entry_object(of, slot));
            out.set(slot, item);
        }

        return out;
    }

    /// An object whose `get` gives a value.
    jac::Object value_object(Method method, std::uint32_t of = 0) {
        const auto out = jac::Object::create(m_seat.machine().context());
        out.set("get", native_method(method, of));
        return out;
    }

    /**
     * What the event translation function makes of a hardware event; empty for one it ignores. A guest's handler gets
     * its host after `now`; any other gets the hardware event's parameters as one object, `{}` for an event without any.
     * Last comes `ctx`, the render's own values.
     */
    jac::Array adapter_input(const std::string& event, DeviceTime time, std::optional<DeviceId> host,
                             EventParameters parameters) const {
        const auto& context = m_seat.machine().context();
        const auto is_function = [&](const jac::Value& value) { return JS_IsFunction(context.get(), value.getVal()) != 0; };

        // Not through a JS function that looks the handler up: each adapter's engine would hold it.
        const auto now = static_cast<double>(time.now);
        // The render's own values, which a handler may change too: a menu's cursor that a button moves.
        const auto ctx = m_render_context ? *m_render_context : jac::Value::undefined(context);
        const auto call = [&](jac::Function handler, const auto&... name) {
            if (host)
                return handler.callThis(*m_adapter, name..., now, static_cast<double>(*host), ctx);

            const auto given = jac::Object::create(context);

            for (const auto& parameter : parameters)
                js_set(given, std::string(parameter._name), js_number(static_cast<double>(parameter._value)));

            return handler.callThis(*m_adapter, name..., now, given, ctx);
        };

        if (is_function(*m_adapter))
            return adapter_result(call(m_adapter->template to<jac::Function>(), event));

        // Every object inherits properties such as `toString`, which are no handlers.
        const jac::Value inherited = js_object().template get<jac::Object>("prototype").get(event);
        const jac::Value handler = m_adapter->template to<jac::Object>().get(event);

        if (!is_function(handler) || !inherited.isUndefined())
            return jac::Array::create(context);

        return adapter_result(call(jac::Value(handler).template to<jac::Function>()));
    }

    /// An event translation function's result: nothing, or an event's code and inputs.
    jac::Array adapter_result(const jac::Value& given) const {
        return given.isUndefined() ? jac::Array::create(m_seat.machine().context()) : jac::Array(given);
    }

    /// The argument of callback `number`: an object of the parts it names.
    jac::Value callback_load(std::uint32_t mode, std::uint32_t number) {
        m_callback = {};
        m_callback.mode = mode;
        const auto context = m_seat.machine().context();
        auto line = callback_line('c', number);
        const auto parts = line.next();
        const auto argument = jac::Object::create(context);

        for (Words names(parts, ','); !names.done();) {
            const auto part = jac::Object::create(context);
            if (const auto name = names.next(); !name.empty())
                js_set(argument, name, part.getVal());
        }

        callback_lines('m', [&](Words members) {
            const jac::Value part = argument.get(members.next());

            while (!part.isUndefined() && !members.done()) {
                const auto name = members.next();
                const auto member = members.index();
                if (member == member_literal) {
                    js_set(part, name, js_number(static_cast<double>(members.number())));
                } else if (member & member_container) {
                    m_callback.containers.push_back(container_object(member / member_kinds, true));
                    js_set(part, name, m_callback.containers.back().getVal());
                } else {
                    const auto now = callback_value(member);
                    js_set(part, name, member & member_flag ? JS_NewBool(now != 0) : js_number(now));
                }
            }

            return false;
        });

        const auto effects = line.next();
        while (!line.done())
            callback_capture(argument, line);

        if (effects != "-") {
            m_callback.effects = Words(effects).index();
            js_set(argument, "api", callback_api().getVal());
        }

        return argument;
    }

    /// Puts an event's capture where its path says: `inputs.count`, `neighbor.state.open`.
    void callback_capture(const jac::Object& argument, Words& line) {
        const auto context = m_seat.machine().context();
        const auto path = line.next();
        const auto code = line.index();
        const auto count = line.index();
        const auto list = line.number() != 0 || count != 1;
        jac::Object to = argument;

        for (Words names(path, '.');;) {
            const auto name = names.next();
            if (names.done()) {
                if (!list)
                    return js_set(to, name, js_number(static_cast<double>(capture(code, 0))));

                const auto values = jac::Array::create(context);
                for (std::uint32_t i = 0; i < count; ++i)
                    values.set(i, static_cast<double>(capture(code, i)));

                return js_set(to, name, values.getVal());
            }

            auto next = to.template get<jac::Value>(name);
            if (next.isUndefined()) {
                next = jac::Object::create(context);
                js_set(to, name, next.getVal());
            }

            to = jac::Object(next);
        }
    }

    /// The object of container `index`, whose methods act at once; `writes` for a callback's. Made for each call, as a
    /// callback could keep something on it.
    jac::Object container_object(std::uint32_t index, bool writes) {
        const auto out = jac::Object::create(m_seat.machine().context());
        const auto array = index < m_containers.size() && m_containers[index].kind == ContainerKind::Array;
        for (auto i = static_cast<std::uint32_t>(Method::Size); i <= static_cast<std::uint32_t>(Method::Set); ++i) {
            const auto method = static_cast<Method>(i);
            if (method <= Method::Has || (writes && array == (method == Method::Set)))
                out.set(container_methods[i], native_method(method, index));
        }

        return out;
    }

    /// A callback's api: what the DSL could do where it runs, each a function of its name in the member that does it,
    /// as `api.send.claim` and `api.timers.ring.start`. What cannot be done there is absent, so that calling it throws.
    jac::Object callback_api() {
        const auto context = m_seat.machine().context();
        const auto out = jac::Object::create(context);
        const auto group = [&](const std::string& name) {
            auto found = out.template get<jac::Value>(name);
            if (found.isUndefined()) {
                found = jac::Object::create(context);
                js_set(out, name, found.getVal());
            }

            return jac::Object(found);
        };

        std::uint32_t number = 0;
        for (auto line = callback_line('e', m_callback.effects); !line.done(); ++number) {
            const auto what = line.next();
            if (what.empty())
                break;

            const auto name = line.next();
            line.skip(1);
            line.skip(line.number() * 5);

            if (what == "schedule") {
                const auto timer = jac::Object::create(context);
                timer.set("start", native_method(Method::Schedule, number));
                timer.set("cancel", native_method(Method::Cancel, number));
                js_set(group("timers"), name, timer.getVal());
            } else if (what != "send" && what != "push") {
                // A shared value's operation.
                group(what).set(name, native_method(Method::Change, number));
            } else {
                // The root's timeline events are sent as a device's requests are.
                group(what == "push" ? "send" : what).set(name, native_method(Method::Message, number));
            }
        }

        callback_lines('s', [&](Words shared) {
            while (!shared.done()) {
                const auto name = shared.next();
                const auto target = shared.index();

                if (shared.number() != 0 && !(m_callback.mode & (guard_mode | no_lvar_mode))) {
                    constexpr std::array members{"raise", "max", "add", "add"}; // By `LvarKind`.
                    group(members[static_cast<std::size_t>(m_lvars[target].kind)])
                        .set(name, native_method(Method::Contribute, target));
                }

                if (m_callback.mode & root_mode)
                    group("read").set(name, native_method(Method::Read, target));
            }

            return false;
        });

        js_set(out, "self", js_number(static_cast<double>(m_context.owner_identity)));
        js_set(out, "counterpart", js_number(static_cast<double>(m_context.counterpart)));

        if (m_entry != no_entry && m_events[m_entry].timed) {
            js_set(out, "time", js_number(event_time()));
        } else {
            // Reading the time of an event that records none is a mistake, not `undefined`.
            const auto property = jac::Object::create(context);
            property.set("get", native_method(Method::Time));
            js_object().template invoke<jac::Value>("defineProperty", out, "time", property);
        }

        return out;
    }

    jac::Object js_object() const {
        return m_seat.machine().context().getGlobalObject().template get<jac::Function>("Object");
    }

    jac::Array js_keys(const jac::Value& object) const {
        return js_object().template invoke<jac::Array>("keys", object);
    }

    /// A number a callback gives; never converted, which could run the author's `valueOf`.
    static double callback_number(const jac::Value& value) {
        if (!value.isNumber())
            throw std::runtime_error("a call takes a number");

        const auto out = value.template to<double>();
        if (std::isnan(out))
            throw std::runtime_error("a call takes a number");

        return out;
    }

    /// A number given to the api, as a field takes one: clamped and rounded down.
    static double callback_number(const jac::Value& value, double min, double max) {
        return std::floor(std::clamp(callback_number(value), min, max));
    }

    /// Runs what `native_method` made a function of.
    jac::Value method(std::uint32_t data, const std::vector<jac::Value>& arguments) {
        const auto context = m_seat.machine().context();
        const auto method = static_cast<Method>(data & 31);
        const auto container = data >> 5;
        const auto argument = [&](std::size_t i) {
            return i < arguments.size() ? arguments[i] : jac::Value::undefined(context);
        };
        const auto a = argument(0), b = argument(1);
        const auto read = [&](double kind, double at) {
            return field_read(m_state, container, jac::Value::from(context, kind), jac::Value::from(context, at));
        };
        const auto write = [&](std::uint32_t kind, std::uint64_t value, std::uint32_t at) {
            if (m_callback.mode & guard_mode)
                throw std::runtime_error("a container cannot be written here by a callback");

            container_write(container, kind, value, at);
        };

        switch (method) {
        case Method::Size:
            return read(0, 0);
        case Method::At:
            return read(1, callback_number(a));
        case Method::Last:
            return read(2, 0);
        case Method::Has:
            return read(3, callback_number(a));
        case Method::Append:
            write(0, id(callback_number(a)), 0);
            break;
        case Method::Pop:
            write(1, 0, 0);
            break;
        case Method::Clear:
            write(2, 0, 0);
            break;
        case Method::Set:
            write(3, id(callback_number(b)), word(callback_number(a)));
            break;
        case Method::Message:
            callback_message(container, a);
            break;
        case Method::Schedule:
            set(callback_due(container), event_time() + id(callback_number(a, min_schedule_ms, 0xffffffffu)));
            break;
        case Method::Cancel:
            set(callback_due(container), 0);
            break;
        case Method::Change: {
            const auto effect = callback_effect(container);
            if (effect.what == "send" || effect.what == "push" || effect.what == "schedule")
                throw std::runtime_error("this callback's api cannot do that");

            share(effect.code, effect.what == "raise" ? 1 : callback_number(a, 0, 0x7fffffff), effect.what == "subtract");
            break;
        }
        case Method::Contribute:
            callback_contribute(container, a);
            break;
        case Method::Read:
            if (!(m_callback.mode & root_mode))
                throw std::runtime_error("a shared field cannot be read here by a callback");

            return jac::Value::from(context, static_cast<double>(
                                                 lvar_value(container, a.isUndefined() ? 0 : word(callback_number(a)))));
        case Method::Time:
            return jac::Value::from(context, static_cast<double>(event_time()));
        case Method::Number:
            return field_read(m_before, container, jac::Value::undefined(context), a);
        case Method::Flag:
            return jac::Value::from(context, operand(container) != 0);
        case Method::LvarNumber:
            return jac::Value::from(context, static_cast<double>(lvar_value(lvar_target(container), container >> lvar_slot_shift)));
        case Method::LvarFlag:
            return jac::Value::from(context, lvar_value(lvar_target(container), container >> lvar_slot_shift) != 0);
        case Method::Shared: {
            const auto value = shown(container & (shared_flag - 1));

            if (!value)
                throw std::runtime_error("no shared value to show here");

            if (container & shared_flag)
                return jac::Value::from(context, *value != 0);

            return jac::Value::from(context, *value);
        }
        case Method::Scheduled: {
            const auto name = a.toString();
            const auto found = std::ranges::find(m_scheduled, name, &std::pair<std::string, std::uint32_t>::first);
            if (found == m_scheduled.end())
                throw std::runtime_error("No scheduled event " + name);

            return value_object(Method::Due, found->second);
        }
        case Method::Due: {
            const auto due = operand(container);
            return due ? jac::Value::from(context, static_cast<double>(due)) : jac::Value::undefined(context);
        }
        case Method::GameTime:
            return jac::Value::from(context, static_cast<double>(game_time()));
        case Method::GameLeft:
            game_time();
            return m_game_left ? jac::Value::from(context, static_cast<double>(*m_game_left))
                               : jac::Value::undefined(context);
        case Method::Paused:
            return jac::Value::from(context, m_paused);
        case Method::Provisioning:
            return jac::Value::from(context, m_provisioning);
        case Method::GuestOn:
            return m_guest && *m_guest ? guest_object(**m_guest) : jac::Value::undefined(context);
        case Method::EntryGet:
            return entry_object(container, entry_slot(m_entries.at(container), a));
        case Method::Entries:
            return entry_list(container);
        case Method::KeyName: {
            const auto [field, list] = m_key_params.at(container);
            const auto* names = setup_list(list);
            const auto at = operand(field);
            return names && at < names->size() ? jac::Value::from(context, (*names)[at]) : jac::Value::undefined(context);
        }
        case Method::Event: {
            if (container == 0 || container > m_event_count || arguments.size() != m_events[container - 1].adapter_inputs)
                throw std::runtime_error("event " + std::to_string(container) + " given the wrong number of inputs");

            const auto words = jac::Array::create(context);
            words.set(0u, static_cast<double>(container));
            for (std::uint32_t i = 0; i < arguments.size(); ++i)
                words.set(i + 1, arguments[i]);

            return words;
        }
        case Method::Sense: {
            if (!m_sensors)
                throw std::runtime_error("hardware readings outside the poll function");

            const auto name = a.toString();
            const auto value = m_sensors->reading(name);
            if (!value)
                throw std::runtime_error("The hardware has no reading " + name);

            return jac::Value::from(context, static_cast<double>(*value));
        }
        }

        return jac::Value::undefined(context);
    }

    static constexpr double min_schedule_ms = 1000; ///< device-class.ts `minScheduleDelay`

    /// Something the running callback's api may do: what, its code, a start's neighbor capture, and its data's shape.
    struct CallbackEffect {
        std::string what;
        std::uint32_t code;
        std::uint32_t count;
        Words data;
    };
    static constexpr std::uint32_t no_effects = ~0u;

    /// Effect `number` of the running callback's, as `callback_api` gave it. A function the callback before kept may ask
    /// for one this callback lacks.
    CallbackEffect callback_effect(std::uint32_t number) const {
        for (auto line = callback_line('e', m_callback.effects);; --number) {
            auto what = line.next();
            if (what.empty())
                throw std::runtime_error("this callback's api cannot do that");

            line.skip(1);
            const auto code = line.index();
            const auto count = line.index();
            if (number == 0)
                return {.what = std::move(what), .code = code, .count = count, .data = line};

            line.skip(std::size_t{count} * 5);
        }
    }

    /// The field of the due time that effect `number` sets.
    std::uint32_t callback_due(std::uint32_t number) const {
        const auto effect = callback_effect(number);
        if (effect.what != "schedule")
            throw std::runtime_error("this callback's api cannot do that");

        return effect.code;
    }

    /// Sends a request, or pushes a timeline event, once a callback.
    void callback_message(std::uint32_t number, const jac::Value& given) {
        auto effect = callback_effect(number);
        if (effect.what != "send" && effect.what != "push")
            throw std::runtime_error("this callback's api cannot do that");

        const auto data = callback_data(effect, given);
        if (effect.what == "send")
            return emit(Entry::Request, effect.code, data);

        if (m_callback.pushed)
            throw std::runtime_error("at most one push an event");

        m_callback.pushed = true;
        emit(Entry::Reaction, effect.code, data);
    }

    /// Adds to LVar `target`, which all devices share: raises a Flag, joins `a` to a Max, adds `a` to a counter. The
    /// entries of a `keyed` or `indexed` value are out of a callback's reach.
    void callback_contribute(std::uint32_t target, const jac::Value& a) {
        if (m_callback.mode & (guard_mode | no_lvar_mode) || m_lvars[target].slots != 1)
            throw std::runtime_error("a shared field cannot be written here by a callback");

        const auto& bounds = m_target_definitions[target].field.bounds;
        const auto amount = [](const jac::Value& value, double min, double max) {
            return word(callback_number(value, min, max));
        };

        switch (m_lvars[target].kind) {
        case LvarKind::Flag:
            return contribute(target, 0, 1);
        case LvarKind::Max:
            return contribute(target, 0, amount(a, static_cast<double>(bounds.min), static_cast<double>(bounds.max)));
        case LvarKind::Counter:
            return contribute(target, 0, amount(a, 0, 0xffffffffu));
        }
    }

    /// The values of a message's data in their declared order, each clamped, from the object a callback gives.
    jac::Array callback_data(CallbackEffect& effect, const jac::Value& given) const {
        const auto out = jac::Array::create(m_seat.machine().context());
        if ((given.isUndefined() ? 0 : js_keys(given).length()) != effect.count)
            throw std::runtime_error("the data has the wrong names");

        for (std::uint32_t i = 0, at = 0; i < effect.count; ++i) {
            const auto name = effect.data.next();
            const auto min = static_cast<double>(effect.data.number());
            const auto max = static_cast<double>(effect.data.number());
            const auto count = effect.data.index();
            const auto list = effect.data.number() != 0;
            const auto value = jac::Object(given).template get<jac::Value>(name);

            if (!list) {
                out.set(at++, callback_number(value, min, max));
                continue;
            }

            if (!value.isArray() || jac::Array(value).length() != count)
                throw std::runtime_error("the data needs " + std::to_string(count) + " of " + name);

            for (std::uint32_t j = 0; j < count; ++j)
                out.set(at++, callback_number(jac::Array(value).template get<jac::Value>(j), min, max));
        }

        return out;
    }

    double callback_value(std::uint32_t member) const {
        const auto index = member / member_kinds;
        if (member & member_lvar)
            return lvar_value(index, 0);

        if (!m_state || index >= m_field_count)
            throw std::runtime_error("field read outside invocation or bounds");

        return static_cast<double>(load_value(*m_state, placement(index)));
    }

    /// Writes back what callback `number` changed in its argument.
    void callback_store(const jac::Object& argument, std::uint32_t mode, std::uint32_t number) {
        const auto parts = callback_line('c', number).next();
        std::size_t container = 0;

        callback_lines('m', [&](Words members) {
            const auto name = members.next();
            auto named = false;
            for (Words all(parts, ','); !all.done();)
                named |= all.next() == name;

            if (!named)
                return false;

            const auto other = [&](const std::string& has) {
                throw std::runtime_error(name + " has other fields than the class: " + has);
            };
            const jac::Value part = argument.get(name);
            if (!part.isObject())
                other("it is no object");

            std::size_t count = 0;
            for (; !members.done(); ++count) {
                const auto field = members.next();
                const auto member = members.index();
                if (member == member_literal) {
                    double now = 0;
                    JS_ToNumber(m_seat.machine().context().get(), &now, checked(JS_GetPropertyStr(m_seat.machine().context().get(), part.getVal(), field.c_str())));
                    if (now != static_cast<double>(members.number()))
                        throw std::runtime_error(field + " cannot be written here by a callback");
                } else if (member & member_container) {
                    const auto given = checked(JS_GetPropertyStr(m_seat.machine().context().get(), part.getVal(), field.c_str()));
                    if (given != m_callback.containers.at(container++).getVal())
                        throw std::runtime_error(field + " cannot be written here by a callback");
                } else {
                    callback_write(mode, part, field, member);
                }
            }

            // A misspelled field, or one of another part, would be lost without a word.
            if (const auto keys = js_keys(part); keys.length() != count)
                other(keys.template invoke<std::string>("join", ", "));

            return false;
        });
        m_callback.containers.clear();
    }

    /// Writes back a field the callback changed: a number clamps to its bounds, a Flag only raises, a GCounter takes
    /// the difference as its own contribution. What cannot be throws, a hard error.
    void callback_write(std::uint32_t mode, const jac::Value& object, const std::string& name, std::uint32_t member) {
        auto* ctx = m_seat.machine().context().get();
        const auto given = checked(JS_GetPropertyStr(ctx, object.getVal(), name.c_str()));
        const auto number = JS_IsNumber(ctx, given) != 0;
        double next = 0;
        if (member & member_flag)
            next = jac::Value(m_seat.machine().context(), given).template to<bool>() ? 1 : 0;
        else if (number)
            JS_ToNumber(ctx, &next, given);

        const auto index = member / member_kinds;
        const auto is_flag = (member & member_flag) != 0;
        const auto is_lvar = (member & member_lvar) != 0;
        const auto old = callback_value(member);

        if (next == old && (is_flag || number))
            return;

        if ((mode & guard_mode) ||
            (is_lvar ? (mode & no_lvar_mode) != 0
                     : m_fields[index].readonly ||
                           ((mode & transaction_mode) && m_fields[index].scope == FieldScope::Global)))
            throw std::runtime_error(name + " cannot be written here by a callback");

        if (is_flag && next == 0)
            throw std::runtime_error("a Flag only raises");

        if (!is_flag && (!number || std::isnan(next)))
            throw std::runtime_error(name + " takes a number");

        if (is_lvar) {
            if (next < old)
                throw std::runtime_error("a GCounter only grows");

            return contribute(index, 0, word(std::floor(next - old)));
        }

        const auto& bounds = m_fields[index].field.bounds;
        const auto wide = placement(index).width > 4;

        if (!wide && m_context.exact && (next < bounds.min || next > bounds.max)) {
            m_valid = false;
            return;
        }

        set(index, id(std::floor(std::clamp(next, wide ? 0.0 : static_cast<double>(bounds.min),
                                            wide ? 0x1p48 - 1 : static_cast<double>(bounds.max)))));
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

    /// `param`: the change of a runtime param, which nothing else writes.
    void set(std::uint32_t index, std::uint64_t value, bool param = false) {
        if (!m_mutable || !m_state || index >= m_field_count || m_fields[index].readonly != param)
            throw std::runtime_error("field mutation outside action or immutable info");

        // A write clamps to its field's bounds.
        // Under ABI 1 a value its width cannot hold fails the action at the end.
        if (const auto& bounds = m_fields[index].field.bounds; clamps(index))
            value = std::clamp<std::uint64_t>(value, bounds.min, bounds.max);

        if (m_valid && !assign(*m_state, index, value))
            m_valid = false;

        if (m_valid && m_effects && m_abi == partial_abi && !param && !quantity(index))
            m_effects->wrote({.kind = Write::Kind::Set, .target = static_cast<std::uint8_t>(index), .value = value});
    }

    /// Whether writes to field `index` clamp to its bounds: a number's, in the partial-root runtime; a device id is not
    /// a quantity, and an exact run's write past its bounds fails.
    bool clamps(std::uint32_t index) const {
        return m_abi == partial_abi && placement(index).width <= 4 && !m_context.exact;
    }

    std::uint64_t capture(std::uint32_t code, std::uint32_t element) const {
        if (m_entry == no_entry)
            throw std::runtime_error("capture outside event");

        for (const auto& descriptor : captures(m_events[m_entry])) {
            if (descriptor.code != code)
                continue;

            if (element >= descriptor.count)
                break;

            if (descriptor.recorded)
                return load_value(m_values, descriptor.at(element));

            if (m_context.id.sequence == 0)
                break;

            return detail::bounded_capture(
                detail::capture_word(m_context, static_cast<std::uint32_t>(m_entry + 1), code, element),
                descriptor.min, static_cast<std::uint32_t>(descriptor.max));
        }

        throw std::runtime_error("invalid event capture");
    }

    /// Shared value `slot` as the device shows it, where it does; past them, a count of devices.
    std::optional<double> shown(std::uint32_t slot) const {
        if (slot >= m_shared.size() + m_devices.counts.size())
            throw std::runtime_error("no such shared value");

        const auto value = m_reads ? m_reads->shared(slot) : std::nullopt;
        return value ? std::optional<double>(*value) : std::nullopt;
    }

    /// An event changes shared value `slot`, by the operation its kind has.
    void share(std::uint32_t slot, double amount, bool subtract) {
        if (!m_mutable || !m_effects || slot >= m_shared.size())
            throw std::runtime_error("a shared value changes only in an event's action");

        const auto change = static_cast<std::int32_t>(std::min<std::uint32_t>(word(amount), 0x7fffffffu));
        m_shares.push_back({.operation = shared::operation(m_shared[slot].kind),
                            .slot = static_cast<std::uint8_t>(slot),
                            .amount = subtract ? -change : change});
        m_effects->share(m_shares.back());
    }

    /// The running partial-root runtime LVar `target`, and its slot index; outside one, or for a bad slot, it throws.
    std::pair<const Lvar&, std::uint32_t> lvar_slot(std::uint32_t target, std::uint32_t slot) const {
        if (!m_reads || target >= m_target_count)
            throw std::runtime_error("LVar access outside a partial-root runtime rule");

        const auto& lvar = m_lvars[target];
        if (slot >= lvar.slots)
            throw std::runtime_error("LVar slot out of range");

        return {lvar, slot};
    }

    /// An environment LVar's joined value from `Reads`, reported to `Effects`; a local one is this class's own word.
    /// The target index of an adapter's LVar read (`lvar_slot_shift`).
    static std::uint32_t lvar_target(std::uint32_t of) {
        return of & ((1u << lvar_slot_shift) - 1);
    }

    std::uint32_t lvar_value(std::uint32_t target, std::uint32_t slot) const {
        const auto [lvar, index] = lvar_slot(target, slot);
        const auto& definition = m_target_definitions[target];
        if (!definition.external)
            return static_cast<std::uint32_t>(load_value(*m_before, component_placement(lvar, index)));

        // A renderer reads what this device knows, or 0 without reads, and records nothing.
        if (!m_reads)
            return 0;

        const auto value = m_reads->lvar(definition.field.code, slot);

        if (m_effects)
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
            m_valid = m_valid && value <= 0xffffffffu - component;
            break;
        }

        if (!m_valid)
            return;

        store_value(*m_state, at,
                    lvar.kind == LvarKind::Max    ? std::max(component, value)
                    : lvar.kind == LvarKind::Flag ? 1u
                                                  : component + value);

        if (m_effects && lvar.kind != LvarKind::Counter)
            m_effects->wrote({.kind = lvar.kind == LvarKind::Max ? Write::Kind::Max : Write::Kind::Raise,
                              .target = static_cast<std::uint8_t>(m_field_count + component_index(target, index)),
                              .value = value});
    }

    /// The index among the own components (`component`) of `target`'s slot `slot`.
    std::size_t component_index(std::uint32_t target, std::uint32_t slot) const {
        std::size_t index = slot;

        for (std::size_t i = 0; i < target; ++i) {
            if (m_lvars[i].component != no_component)
                index += m_lvars[i].slots;
        }

        return index;
    }

    /// A request (`Entry::Request`) or timeline event (`Entry::Reaction`) from a partial-root runtime action, in its
    /// layout.
    void emit(Entry entry, std::uint32_t type, jac::Array data) {
        if (!m_mutable || !m_effects)
            throw std::runtime_error("message outside a partial-root runtime action");

        std::array<std::uint8_t, max_record_bytes> buffer{};
        detail::PacketWriter writer(buffer);
        std::uint32_t at = 0;

        for (std::size_t i = 0; i < m_layout_count; ++i) {
            const auto& layout = m_layouts[i];
            if (layout.entry != entry || layout.type != type)
                continue;

            for (std::uint32_t j = 0; j < layout.count; ++j, ++at) {
                const auto value = at < data.length() ? word(data.get<double>(at)) : 0;
                m_valid = m_valid && value >= layout.min && value <= layout.max &&
                          writer.value(value, value_width(layout.max));
            }
        }

        if (!message_bytes(entry, type) || data.length() != at)
            throw std::runtime_error("undeclared message or wrong data length");

        if (!m_valid)
            return;

        if (entry == Entry::Request)
            m_effects->request(type, *writer.written());
        else
            m_effects->push_timeline_event(type, *writer.written());
    }

    bool run(State& state, const Payload& payload, const ExecutionContext& context, unsigned phase) {
        if (!valid_payload(payload))
            return false;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto candidate = state;
        Invocation active(*this, candidate, std::nullopt, &state);
        m_entry = payload[0] - 1u;
        m_values = std::span(payload).subspan(2);
        m_context = context;
        m_valid = true;

        // A reaction applies timeline event n once, after n − 1: its history then holds n, whether its guard holds or
        // not.
        if (m_events[m_entry].entry == Entry::Reaction) {
            const auto number = load_value(m_values, {.offset = 0, .width = 2});

            if (number <= timeline_events(candidate) || !store_value(candidate, timeline_placement(), number))
                return false;
        }

        m_seat.enter();
        if (phase == 0) {
            ++m_logic_calls;
            // A guard that read a container past its size is false (docs/storage.md).
            if (!handle(payload[0], 0) || !m_valid)
                return false;
        }

        m_mutable = true;
        ++m_logic_calls;
        if (!handle(payload[0], phase == 0 ? 1u : phase) || !m_valid)
            return false;

        for (std::size_t i = 0; i < m_field_count; ++i) {
            if (!detail::within_setup_bounds(value(candidate, i), m_fields[i].field.bounds))
                return false;
        }

        state = candidate;
        return true;
    }
};

/// The class runtime every device and the root run, at the device limits.
using SessionGame = JsGame<>;

/**
 * @brief Load one class of a package into `engine`: its logic, and the device adapter's range when one is given.
 *
 * Each phase's code is read from storage just before it is evaluated, so only one is held at a time.
 * @throws std::runtime_error If the code throws, its class code or ownership disagrees with the index, or a discard
 * game has stable events or an event without a word for its creation time.
 */
template <class Game>
std::unique_ptr<Game> load_class(const PackageIndex& index, const PackageCode& code, std::size_t class_index,
                                 std::optional<PackageIndex::Range> adapter,
                                 std::shared_ptr<JsEngine> engine) {
    const auto logic = index.logic_range(class_index);
    auto game = std::make_unique<Game>([&] { return code(logic); },
                                       adapter ? typename Game::CodeReader([&] { return code(*adapter); })
                                               : typename Game::CodeReader(),
                                       std::move(engine));

    if (game->class_id() != class_index + 1 || game->owner_scoped() != index.classes[class_index].owner_scoped)
        throw std::runtime_error("class code does not match package catalog");

    if (game->abi() != format_version)
        throw std::runtime_error("class logic is not of the package's format version");

    return game;
}

/// The class in an engine of its own, its arena `memory_limit` bytes.
template <class Game>
std::unique_ptr<Game> load_class(const PackageIndex& index, const PackageCode& code, std::size_t class_index,
                                 std::optional<PackageIndex::Range> adapter, std::size_t memory_limit) {
    return load_class<Game>(index, code, class_index, adapter, std::make_shared<JsEngine>(memory_limit));
}

} // namespace bricks::tet::bayou
