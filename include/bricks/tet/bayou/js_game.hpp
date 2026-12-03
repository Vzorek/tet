#pragma once

#include "bricks/tet/bayou/card_report.hpp"
#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/setup.hpp"
#include "bricks/tet/package.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace bricks::tet::bayou {

/**
 * @brief Time as one board sees it while it handles hardware input or renders. Never replicated.
 *
 * Rules never read it: a timed event records the game time once, and replay reads that record.
 */
struct BoardTime {
    std::uint64_t now = 0;  ///< The board's local clock in ms, a hardware value.
    std::uint32_t game = 0; ///< Game time: how long the run has been running, by this board's timeline.
};

/// Who may see a field, as declared (`local`, `neighborhood`, `global`, `environment`). See tet/docs/scoped-setup.md.
enum class FieldScope : std::uint8_t { Local = 1, Neighborhood = 2, Global = 3, Environment = 4 };

/// A field's numeric code (owner class × 65536 + field code) and its declared scope.
struct FieldDescription {
    std::uint32_t code = 0;
    FieldScope scope = FieldScope::Local;
};

/**
 * Runtime-loaded game logic, with an optional hardware adapter. Template arguments
 * are firmware capacity limits, never game schemas. Only compiler-generated
 * deterministic handlers may be installed; this is not a verifier for arbitrary
 * JavaScript callbacks. Logic and adapter register in two sealed phases; see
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
    using State = std::array<std::uint32_t, Fields>;
    using Payload = WordPayload<Words>;
    // 24 KiB on the MCU. Host words are wider; this is an arena budget only,
    // not a claim about whole-device RAM (bindings and replicas add overhead).
    static constexpr std::size_t arena_bytes = 6144 * sizeof(JSWord);

    struct Check {
        JsGame* game;
        bool admission = false;
        explicit operator bool() const {
            return true;
        }

        bool operator()(const State& state, const Payload& payload, const ExecutionContext& context) const {
            // A card report rides in its reader's history and is never executed.
            if (CardReport::marks(payload[0]))
                return CardReport::decode(payload).has_value();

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
            if (CardReport::marks(payload[0]))
                return;

            game->run(state, payload, context, reconciliation ? 2 : 1);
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
     * @param logic Generated game logic. It may register only logic: configure, field, target, event,
     * captureDefinition and install. Registration of logic is sealed before the adapter runs.
     * @param adapter Hardware adapter, if any. It may register only adapter and renderer.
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

    /// Scalar field `index` (a state index): its code and scope.
    FieldDescription field(std::size_t index) const {
        return describe(m_fields.at(index));
    }

    /// Monotonic field `index` (a ledger target): its code and scope.
    FieldDescription target(std::size_t index) const {
        return describe(m_target_definitions.at(index));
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
    // a player's baseline, setup row, MAC or external environment values.
    State initial(const SetupContext& setup = {}, std::span<const SetupEntry> external = {}) const {
        State result{};
        for (std::size_t i = 0; i < m_field_count; ++i)
            result[i] = setup_value(m_fields[i], setup, external);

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

    // Three identity words plus native setup values. Pass this to NativeJournal's
    // SetupWords parameter. The cache's existing 64-bit object identity is local
    // journal metadata; it is not added to Bayou packets.
    static constexpr std::size_t setup_words = 3 + Fields + Targets;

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
                std::copy(state.begin(), state.end(), words.begin() + 3);
                std::copy(stable.begin(), stable.end(), words.begin() + 3 + Fields);
                return true;
            },
            [&](ReplicaType& target, std::span<const std::uint32_t, setup_words> words) {
                if (words[0] != static_cast<std::uint32_t>(package_id) ||
                    words[1] != static_cast<std::uint32_t>(package_id >> 32) || words[2] != class_id)
                    return false;

                State state{};
                std::array<std::uint32_t, Targets> stable{};
                std::copy_n(words.begin() + 3, Fields, state.begin());
                std::copy_n(words.begin() + 3 + Fields, Targets, stable.begin());
                for (std::size_t i = 0; i < Fields; ++i) {
                    if (i < m_field_count ? !detail::within_setup_bounds(state[i], m_fields[i].field.bounds)
                                          : state[i] != 0)
                        return false;
                }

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
     * Hardware adapters record input words once; replay never invokes them. The adapter is called as
     * `adapter(event, now)` and can read the board's game time; a timed event records that game time. A proxied
     * class's adapter runs on a reader during a tap and is called as `adapter(event, now, host)`, where `host` is
     * the reader's owner id.
     */
    std::optional<Payload> input(const std::string& event, const State& state, BoardTime time,
                                 std::optional<std::uint32_t> host = std::nullopt) {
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
            throw std::runtime_error("adapter input exceeds packet capacity");

        Payload payload{};
        for (std::uint32_t i = 0; i < values.length(); ++i)
            payload[i] = word(values.template get<double>(i));

        // Recorded times follow the inputs; an adapter cannot supply them.
        if (!valid_payload(payload) || (reserved_words(payload) && values.length() > input_end(payload)))
            throw std::runtime_error("invalid adapter event payload");

        return record_time(payload, time.game);
    }

    /**
     * Write the game time into a timed event's time word; any other payload is returned unchanged.
     * Every local submission passes through `record`, so the recorded time is always the creating board's.
     */
    Payload record_time(Payload payload, std::uint32_t game_time) const {
        if (const auto index = recorded_time_word(payload); index < Words)
            payload[index] = game_time;

        return payload;
    }

    /**
     * Write what the creating board records: its game time into a timed event, and, in a pausable game, which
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
            if (event.input_words + 2u + event.timed > Words)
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

    /// Session clock at which a valid event was created, in a game that records it.
    std::optional<TimePoint> created(const Payload& payload) const {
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
     * The scheduled event that is due at this game time, as its board submits it: the one whose due-time field holds
     * the earliest nonzero time not after `game_time`. Its guard and recorded time are checked like any event's.
     */
    std::optional<Payload> due(const State& state, std::uint32_t game_time) const {
        std::optional<Payload> out;
        std::uint32_t earliest = 0;

        for (std::size_t i = 0; i < m_event_count; ++i) {
            const auto field = m_events[i].due_field;
            if (field == no_due_field)
                continue;

            const auto at = state[field];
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
     * `renderer(paused, now)`. The pause, `now` and the game time are presentation context only;
     * actions and replay never receive them.
     */
    std::string render(const State& state, bool paused, BoardTime time) {
        if (!m_renderer || m_state)
            throw std::runtime_error("renderer unavailable or recursive game invocation");

        auto snapshot = state;
        Invocation active(*this, snapshot, time.game);
        m_machine.resetWatchdog();
        return m_renderer->template call<std::string>(paused, static_cast<double>(time.now));
    }

  private:
    /// Logic registers first and is sealed before the adapter runs, so the adapter cannot add or replace logic.
    enum class Phase { Logic, Adapter, Sealed };

    struct Definition {
        SetupField field{};
        bool external = false;
        bool readonly = false;
        FieldScope scope = FieldScope::Local;
    };

    static constexpr std::uint16_t no_due_field = 0xffff;

    struct Event {
        StableContribution stable{};
        std::uint16_t capture_begin = 0;
        std::uint16_t capture_count = 0;
        std::uint16_t input_words = 0;
        std::uint16_t due_field = no_due_field; ///< A scheduled event: the field holding its due game time.
        bool reject_on_submit = false;
        bool timed = false; ///< The word after the recorded inputs holds the game time of its creation.
    };

    // Clears borrowed transaction pointers even when JS throws or times out.
    class Invocation {
      public:
        /// @param game_time The board's game time, given only to adapters and renderers.
        Invocation(JsGame& game, State& state, std::optional<std::uint32_t> game_time = std::nullopt) : m_game(game) {
            game.m_state = &state;
            game.m_game_time = game_time;
        }

        ~Invocation() {
            m_game.m_state = nullptr;
            m_game.m_payload = nullptr;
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
    std::array<Definition, Fields> m_fields{};
    std::array<Definition, Targets> m_target_definitions{};
    std::array<Lattice, Targets> m_targets{};
    std::array<Event, Events> m_events{};
    std::array<RandomCapture, Captures> m_captures{};
    std::size_t m_field_count = 0;
    std::size_t m_target_count = 0;
    std::size_t m_event_count = 0;
    std::size_t m_capture_count = 0;
    bool m_configured = false;
    Phase m_phase = Phase::Logic;
    bool m_owner_scoped = false;
    std::uint32_t m_class_id = 0;
    State* m_state = nullptr;
    const Payload* m_payload = nullptr;
    ExecutionContext m_context{};
    std::optional<std::uint32_t> m_game_time; ///< Set only while an adapter or renderer runs.
    bool m_mutable = false;
    bool m_valid = false;
    bool m_creation = false; ///< Every event records its session clock creation time (pausable games).
    std::uint64_t m_logic_calls = 0;

    static std::uint32_t word(double value) {
        if (!std::isfinite(value) || value < 0 || value > 0xffffffffu || std::floor(value) != value)
            throw std::runtime_error("expected u32");

        return static_cast<std::uint32_t>(value);
    }

    void registration(Phase phase) const {
        if (m_phase == Phase::Sealed)
            throw std::runtime_error("game registration is sealed");

        if (m_phase != phase && phase == Phase::Logic)
            throw std::runtime_error("adapters may register only adapter and renderer");

        if (m_phase != phase)
            throw std::runtime_error("game logic cannot register an adapter or renderer");
    }

    /// Nine words, or ten with the scope; code built before scopes were emitted declares none, which reads as local
    /// (environment for an external field).
    static Definition read_definition(jac::Array data) {
        const auto length = data.length();

        if (length != 9 && length != 10)
            throw std::runtime_error("invalid field definition");

        auto at = [&](unsigned index) { return word(data.get<double>(index)); };
        const SetupField definition{
            .code = at(6),
            .bounds = {.min = at(1), .max = at(2)},
            .initializer = {.kind = static_cast<InitKind>(at(3)), .first = at(4), .last = at(5)}};
        const auto scope = length == 10 ? at(9) : at(7) != 0 ? 4 : 1;

        if (at(3) > 2 || at(7) > 1 || at(8) > 1 || scope < 1 || scope > 4 || !valid_setup(std::span(&definition, 1)))
            throw std::runtime_error("invalid setup definition");

        return {.field = definition,
                .external = at(7) != 0,
                .readonly = at(8) != 0,
                .scope = static_cast<FieldScope>(scope)};
    }

    static FieldDescription describe(const Definition& definition) {
        return {.code = definition.field.code, .scope = definition.scope};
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
        module.addExport("configure", ff.newFunction([this](bool owner, double code) {
            registration(Phase::Logic);
            if (m_configured)
                throw std::runtime_error("duplicate configuration");

            m_class_id = word(code);
            if (m_class_id == 0)
                throw std::runtime_error("invalid class code");

            m_configured = true;
            m_owner_scoped = owner;
        }));
        module.addExport("field", ff.newFunction([this](jac::Array data) {
            registration(Phase::Logic);
            const auto index = word(data.get<double>(0u));
            if (index != m_field_count || index >= Fields)
                throw std::runtime_error("field capacity or ordering");

            m_fields[index] = read_definition(data);
            ++m_field_count;
        }));
        module.addExport("target", ff.newFunction([this](jac::Array data, double raw_kind) {
            registration(Phase::Logic);
            const auto index = word(data.get<double>(0u));
            const auto kind = word(raw_kind);
            if (index != m_target_count || index >= Targets || (kind != 0 && kind != 2))
                throw std::runtime_error("target capacity or kind");

            m_target_definitions[index] = read_definition(data);
            if (kind == 0 && m_target_definitions[index].field.bounds.max > 1)
                throw std::runtime_error("invalid flag baseline");

            m_targets[index] = static_cast<Lattice>(kind);
            ++m_target_count;
        }));
        module.addExport("event", ff.newFunction([this](double code, bool reject, double auth, double target,
                                                        double value, double threshold, double minimum) {
            registration(Phase::Logic);
            const auto authorization = word(auth);
            const auto destination = word(target);
            const auto dependency = word(threshold);
            if (word(code) != m_event_count + 1 || m_event_count == Events || authorization > 2 ||
                (authorization == 0 && (destination != no_target || word(value) != 0 || dependency != no_target)) ||
                (authorization != 0 && destination >= m_target_count) ||
                (dependency != no_target && dependency >= m_target_count) ||
                (authorization == 1 && dependency != no_target) || (authorization == 2 && dependency == no_target))
                throw std::runtime_error("invalid event descriptor");

            m_events[m_event_count++] = {.stable = {.authorization = static_cast<Authorization>(authorization),
                                                    .target = static_cast<Target>(destination),
                                                    .value = word(value),
                                                    .threshold = static_cast<Target>(dependency),
                                                    .threshold_value = word(minimum)},
                                         .capture_begin = static_cast<std::uint16_t>(m_capture_count),
                                         .reject_on_submit = reject};
        }));
        module.addExport("captureDefinition", ff.newFunction([this](double event, double code, double min, double max,
                                                                    double count, double offset) {
            registration(Phase::Logic);
            if (word(event) != m_event_count || m_event_count == 0 || m_capture_count == Captures)
                throw std::runtime_error("capture capacity or ordering");

            auto& operation = m_events[m_event_count - 1];
            if (operation.timed)
                throw std::runtime_error("captures must be defined before the recorded time");

            const RandomCapture capture{.code = word(code),
                                        .min = word(min),
                                        .max = word(max),
                                        .count = word(count),
                                        .payload_word = word(offset)};
            if (capture.code == 0 || capture.count == 0 || capture.count > 64 || capture.min > capture.max ||
                (capture.payload_word && (capture.payload_word != operation.input_words + 1u ||
                                          capture.count >= Words || capture.payload_word > Words - capture.count ||
                                          operation.stable.authorization != Authorization::None)))
                throw std::runtime_error("invalid capture descriptor");

            for (const auto& previous : captures(operation)) {
                if (previous.code == capture.code)
                    throw std::runtime_error("duplicate capture code");
            }

            m_captures[m_capture_count++] = capture;
            ++operation.capture_count;
            if (capture.payload_word)
                operation.input_words += capture.count;
        }));
        // The time word follows the recorded inputs, so an event defines it after its captures.
        module.addExport("recordTime", ff.newFunction([this](double event) {
            registration(Phase::Logic);
            if (word(event) != m_event_count || m_event_count == 0)
                throw std::runtime_error("recorded time ordering");

            auto& operation = m_events[m_event_count - 1];
            if (operation.timed || operation.stable.authorization != Authorization::None ||
                operation.input_words + 2u > Words)
                throw std::runtime_error("invalid recorded time descriptor");

            operation.timed = true;
        }));
        // A scheduled event's board submits it once the game time reaches the time in its due field.
        module.addExport("schedule", ff.newFunction([this](double event, double code) {
            registration(Phase::Logic);
            if (word(event) != m_event_count || m_event_count == 0)
                throw std::runtime_error("schedule ordering");

            auto& operation = m_events[m_event_count - 1];
            const auto field = word(code);
            if (!operation.timed || operation.input_words != 0 || operation.due_field != no_due_field ||
                field >= m_field_count || m_fields[field].readonly || m_fields[field].field.bounds.min != 0 ||
                m_fields[field].field.bounds.max != 0xffffffffu)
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
                throw std::runtime_error("duplicate hardware adapter");

            m_adapter = std::move(adapter);
        }));
        module.addExport("renderer", ff.newFunction([this](jac::Function renderer) {
            registration(Phase::Adapter);
            if (m_renderer)
                throw std::runtime_error("duplicate renderer");

            m_renderer = std::move(renderer);
        }));
        module.addExport("read", ff.newFunction([this](double code) { return static_cast<double>(read(word(code))); }));
        module.addExport("capture", ff.newFunction([this](double code, double element) {
            return static_cast<double>(capture(word(code), word(element)));
        }));
        // Rules read only the time their event recorded, never a live clock, so replay cannot flip.
        module.addExport("eventTime", ff.newFunction([this] { return static_cast<double>(event_time()); }));
        // Adapters and renderers read the board's game time, as part of their read-only snapshot.
        module.addExport("gameTime", ff.newFunction([this] {
            if (!m_game_time)
                throw std::runtime_error("game time outside an adapter or renderer");

            return static_cast<double>(*m_game_time);
        }));
        module.addExport("set", ff.newFunction([this](double code, double value) { set(word(code), word(value)); }));
        module.addExport("add", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            if (amount > 0xffffffffu - old) {
                m_valid = false;
                return;
            }

            set(index, old + amount);
        }));
        module.addExport("subtract", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            if (amount > old) {
                m_valid = false;
                return;
            }

            set(index, old - amount);
        }));
        module.addExport("subtractClamped", ff.newFunction([this](double code, double value) {
            const auto index = word(code);
            const auto amount = word(value);
            const auto old = read(index);
            const auto min = m_fields[index].field.bounds.min;
            set(index, old <= min || amount >= old - min ? min : old - amount);
        }));
    }

    std::span<const RandomCapture> captures(const Event& event) const {
        return std::span(m_captures).subspan(event.capture_begin, event.capture_count);
    }

    bool valid_payload(const Payload& payload) const {
        if (payload[0] == 0 || payload[0] > m_event_count)
            return false;

        const auto& event = m_events[payload[0] - 1];
        for (const auto& descriptor : captures(event)) {
            if (descriptor.payload_word) {
                for (std::size_t i = 0; i < descriptor.count; ++i) {
                    const auto value = payload[descriptor.payload_word + i];
                    if (value < descriptor.min || value > descriptor.max)
                        return false;
                }
            }
        }

        for (std::size_t i = event.input_words + 1u + event.timed + m_creation; i < Words; ++i) {
            if (payload[i] != 0)
                return false;
        }

        return true;
    }

    /// Index of the first word after a valid event's recorded inputs.
    std::size_t input_end(const Payload& payload) const {
        return m_events[payload[0] - 1].input_words + 1u;
    }

    /// Words a valid event's creating board records after its inputs.
    std::size_t reserved_words(const Payload& payload) const {
        return m_events[payload[0] - 1].timed + m_creation;
    }

    /// Index of a valid event's creation time word, in a game that records it; `Words` otherwise.
    std::size_t creation_word(const Payload& payload) const {
        if (!m_creation || !valid_payload(payload))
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
        if (!m_payload)
            throw std::runtime_error("event time outside event");

        const auto index = recorded_time_word(*m_payload);
        if (index == Words)
            throw std::runtime_error("event does not record its time");

        return (*m_payload)[index];
    }

    std::uint32_t read(std::uint32_t index) const {
        if (!m_state || index >= m_field_count)
            throw std::runtime_error("field read outside invocation or bounds");

        return (*m_state)[index];
    }

    void set(std::uint32_t index, std::uint32_t value) {
        if (!m_mutable || !m_state || index >= m_field_count || m_fields[index].readonly)
            throw std::runtime_error("field mutation outside action or immutable info");

        if (m_valid)
            (*m_state)[index] = value;
    }

    std::uint32_t capture(std::uint32_t code, std::uint32_t element) const {
        if (!m_payload)
            throw std::runtime_error("capture outside event");

        for (const auto& descriptor : captures(m_events[(*m_payload)[0] - 1])) {
            if (descriptor.code != code)
                continue;

            if (element >= descriptor.count)
                break;

            if (descriptor.payload_word)
                return (*m_payload)[descriptor.payload_word + element];

            if (m_context.id.sequence == 0)
                break;

            return detail::bounded_capture(detail::capture_word(m_context, (*m_payload)[0], code, element),
                                           descriptor.min, descriptor.max);
        }

        throw std::runtime_error("invalid event capture");
    }

    bool run(State& state, const Payload& payload, const ExecutionContext& context, unsigned phase) {
        if (!valid_payload(payload))
            return false;

        if (m_state)
            throw std::runtime_error("recursive game invocation");

        auto candidate = state;
        Invocation active(*this, candidate);
        m_payload = &payload;
        m_context = context;
        m_valid = true;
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
            if (!detail::within_setup_bounds(candidate[i], m_fields[i].field.bounds))
                return false;
        }

        state = candidate;
        return true;
    }
};

/**
 * @brief Load one class of a package: its logic, and the adapter range when one is given.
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

    // A pausable game's events record when they were made, so an authority can skip those made while paused.
    if (index.allow_pause) {
        if (game->has_stable_events())
            throw std::runtime_error("a pausable game cannot have stable events: their effect cannot be taken back");

        game->record_creation();
    }

    return game;
}

} // namespace bricks::tet::bayou
