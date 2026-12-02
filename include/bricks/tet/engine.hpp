#pragma once

#include "bricks/tet/lvar/finite_set.hpp"
#include "bricks/tet/lvar/flag.hpp"
#include "bricks/tet/lvar/gcounter.hpp"
#include "bricks/tet/lvar/levels.hpp"
#include "bricks/tet/lvar/maximum.hpp"
#include "bricks/tet/lvar/network.hpp"
#include "bricks/tet/modification.hpp"
#include "bricks/tet/run_control.hpp"
#include "bricks/tet/runtime_source.hpp"

#include <jac/machine/functionFactory.h>
#include <jac/machine/machine.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace bricks::tet {

namespace detail {

constexpr double max_safe_integer = 9007199254740991.0;
constexpr std::size_t max_fields = 256;
constexpr std::size_t max_set_members = 65535;
constexpr std::size_t max_batch_size = 10;
// mQuickJS reserves its whole arena up front. Keep the same word budget
// on 32-bit MCUs (64 KiB) and 64-bit hosts (128 KiB).
constexpr std::size_t js_memory_limit = 16 * 1024 * sizeof(JSWord);
constexpr std::chrono::milliseconds js_watchdog_timeout{100};
constexpr std::chrono::milliseconds js_load_watchdog_timeout{2000};

inline std::uint32_t length(jac::Array array) {
    return static_cast<std::uint32_t>(array.length());
}

inline std::int64_t to_integer(jac::Value value) {
    if (!value.isNumber())
        throw std::runtime_error("expected number");

    const auto n = value.to<double>();

    if (!std::isfinite(n) || std::floor(n) != n || std::abs(n) > max_safe_integer)
        throw std::runtime_error("expected safe integer");

    return static_cast<std::int64_t>(n);
}

inline std::uint64_t to_natural(jac::Value value) {
    const auto n = to_integer(value);

    if (n < 0)
        throw std::runtime_error("expected nonnegative integer");

    return static_cast<std::uint64_t>(n);
}

inline std::uint64_t schema_hash(const std::string& json) {
    std::uint64_t hash = 14695981039346656037ULL;

    for (unsigned char byte : json) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }

    return hash;
}

} // namespace detail

/**
 * @brief Runs one device's game code in Jaculus and holds its global state.
 *
 * Handlers only produce modifications; Runner commits them after journaling.
 */
class Engine {
  public:
    /**
     * @brief Storage of one global state field.
     */
    using State = std::variant<lvar::Flag, lvar::FiniteSet, lvar::Maximum, lvar::GCounter, lvar::Network, lvar::Levels>;

    /**
     * @brief A modification and the time of its event.
     */
    struct TimedModification {
        Modification modification;
        std::uint64_t time;
    };

    /**
     * @brief One named field of the global state.
     */
    struct Field {
        std::string path;
        std::vector<std::string> members;
        State state;
        bool timed = false;                     ///< Whether the game asks when thresholds were established.
        std::vector<TimedModification> history; ///< Timed fields: what made the state, by time, without redundancy.
    };

    /**
     * @brief Load the firmware runtime and a game bundle, and check that it registered completely.
     * @param code Game bundle compiled for mQuickJS.
     * @param configuration Device choices, as a JSON object.
     * @param expected_role Device class the code must register.
     * @throws std::runtime_error If the definition is incomplete or mismatched.
     */
    Engine(const std::string& code, const std::string& configuration, const std::string& expected_role)
        : m_machine(std::make_unique<jac::MachineBase>()), m_configuration(configuration) {
        m_machine->setMemoryLimit(detail::js_memory_limit);
        m_machine->initialize();
        m_machine->setWatchdogTimeout(detail::js_load_watchdog_timeout);
        m_machine->setWatchdogHandler([] { return true; });
        m_machine->newModule("tet-native", [this](jac::Module& module) { install_native_module(module); });

        eval(std::string(detail::runtime_source), "tet");
        eval(code, "device.js");

        if (!m_defined || !m_dispatch || !m_render || m_role != expected_role)
            throw std::runtime_error("incomplete or mismatched device definition");

        m_sealed = true;
        m_machine->setWatchdogTimeout(detail::js_watchdog_timeout);
    }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /**
     * @brief Run the handler for a hardware event without changing state.
     * @param hardware_event Input name passed to the handler.
     * @param writer Local writer identity, used for counter totals.
     * @param amounts Produce counter amounts instead of totals.
     * @return Validated modifications to journal and commit.
     */
    std::vector<Modification> prepare(const std::string& hardware_event, std::uint64_t writer, bool amounts) {
        m_machine->resetWatchdog();
        auto array = parse(m_dispatch->call<std::string>(hardware_event)).to<jac::Array>();

        if (detail::length(array) > detail::max_batch_size)
            throw std::runtime_error("handler batch exceeds replication packet budget");

        std::vector<Modification> result;
        auto staged = m_fields;
        const auto count = detail::length(array);

        for (std::uint32_t i = 0; i < count; ++i) {
            const auto modification = read_operation(staged, array.get<jac::Object>(i), writer, amounts);

            if (apply(staged, modification, std::numeric_limits<std::uint64_t>::max()) == lvar::Change::Invalid)
                throw std::runtime_error("invalid operation");

            result.push_back(modification);
        }

        return result;
    }

    /**
     * @brief Apply modifications to a copy of the current state.
     * @param time Time of their event. Their order of arrival does not matter.
     * @throws std::runtime_error If any modification is invalid.
     */
    std::vector<Field> stage(const std::vector<Modification>& modifications, std::uint64_t time) const {
        auto next = m_fields;

        for (const auto& modification : modifications) {
            if (apply(next, modification, time) == lvar::Change::Invalid)
                throw std::runtime_error("invalid replicated modification");
        }

        return next;
    }

    /**
     * @brief Replace the current state with a staged one.
     */
    void commit(std::vector<Field> next) {
        m_fields.swap(next);
    }

    /**
     * @brief Forget all state.
     */
    void reset() {
        m_fields = m_bottom;
    }

    /**
     * @brief Modifications that rebuild the current state from bottom.
     */
    std::vector<TimedModification> snapshot() const {
        std::vector<TimedModification> result;

        for (std::size_t i = 0; i < m_fields.size(); ++i) {
            if (m_fields[i].timed) {
                result.insert(result.end(), m_fields[i].history.begin(), m_fields[i].history.end());
                continue;
            }

            std::vector<Modification> modifications;
            append_snapshot(modifications, static_cast<std::uint16_t>(i), m_fields[i].state);

            for (const auto& modification : modifications)
                result.push_back({.modification = modification, .time = 0});
        }

        return result;
    }

    /**
     * @brief Run the device's render function on the current state.
     * @param timeline Relates event times to game time.
     * @param now Current time.
     */
    std::string render(bool paused, const Timeline& timeline, std::uint64_t now) {
        m_machine->resetWatchdog();
        m_timeline = &timeline;
        m_game_time = timeline.elapsed(now);
        m_rendering = true;
        class ResetRendering {
          public:
            explicit ResetRendering(bool& flag) : m_flag(flag) {}

            ~ResetRendering() {
                m_flag = false;
            }

          private:
            bool& m_flag;
        } reset(m_rendering);

        return m_render->call<std::string>(paused);
    }

    /**
     * @brief Identity of the state definition, shared by all devices of a game.
     */
    std::uint64_t schema_id() const {
        return m_schema_id;
    }

  private:
    std::unique_ptr<jac::MachineBase> m_machine;
    std::optional<jac::Function> m_dispatch;
    std::optional<jac::Function> m_render;
    std::vector<Field> m_fields;
    std::vector<Field> m_bottom;
    std::string m_configuration;
    std::string m_role;
    std::uint64_t m_schema_id = 0;
    const Timeline* m_timeline = nullptr; ///< While rendering.
    std::uint64_t m_game_time = 0;
    bool m_sealed = false;
    bool m_rendering = false;
    bool m_defined = false;

    /**
     * @brief Define the global state m_fields. Called once from the device code.
     * @param json Field definitions, sorted by path.
     */
    void define_state(const std::string& json) {
        if (m_sealed || m_defined)
            throw std::runtime_error("duplicate global state");

        auto array = parse(json).to<jac::Array>();

        if (detail::length(array) > detail::max_fields)
            throw std::runtime_error("too many global fields");

        std::vector<Field> next;
        const auto count = detail::length(array);

        for (std::uint32_t i = 0; i < count; ++i) {
            auto field = read_field(array.get<jac::Object>(i));

            if (field.path.empty() || (!next.empty() && next.back().path >= field.path))
                throw std::runtime_error("noncanonical field paths");

            next.push_back(std::move(field));
        }

        m_bottom = next;
        m_fields.swap(next);
        m_schema_id = detail::schema_hash(json);
        m_defined = true;
    }

    /// Remember from now on when the field changed.
    void mark_timed(const std::string& path) {
        if (m_sealed)
            throw std::runtime_error("timed thresholds must be declared while loading");

        const auto index = field_index(m_fields, path);
        m_fields[index].timed = m_bottom[index].timed = true;
    }

    /**
     * @brief Threshold read. Only allowed while rendering.
     * @param json A query: one field's threshold, or one over time. The runtime splits up `all`.
     * @return True once the threshold is established.
     */
    bool observe(const std::string& json) {
        if (!m_rendering)
            throw std::runtime_error("nonblocking observations are only available while rendering");

        return holds(parse(json).to<jac::Object>());
    }

    bool holds(jac::Object query) {
        const auto kind = query.get<std::string>("kind");

        if (kind == "since") {
            const auto time = established_at(query);
            return time && *time <= m_game_time;
        }

        if (kind == "total")
            return read_total(query).at(m_game_time) >= detail::to_natural(query.get<jac::Value>("value"));

        const auto& field = m_fields[field_index(m_fields, query.get<std::string>("path"))];
        return observe_state(field, field.state, query);
    }

    /**
     * @brief Game time since which a threshold is established.
     *
     * Follows from the events and their times alone. An event that arrives late can only make it earlier.
     */
    std::optional<std::uint64_t> established_at(jac::Object query) {
        const auto kind = query.get<std::string>("kind");

        if (kind == "all") {
            auto items = query.get<jac::Array>("items");
            const auto count = detail::length(items);
            std::uint64_t latest = 0;

            for (std::uint32_t i = 0; i < count; ++i) {
                const auto time = established_at(items.get<jac::Object>(i));

                if (!time)
                    return std::nullopt;

                latest = std::max(latest, *time);
            }

            return latest;
        }

        if (kind == "since") {
            const auto time = established_at(query.get<jac::Object>("query"));
            return time ? std::optional(*time + detail::to_natural(query.get<jac::Value>("duration"))) : std::nullopt;
        }

        if (kind == "total")
            return read_total(query).reaches(detail::to_natural(query.get<jac::Value>("value")), m_game_time);

        const auto& field = m_fields[field_index(m_fields, query.get<std::string>("path"))];

        if (!field.timed)
            throw std::runtime_error("threshold was not declared as timed");

        auto state = bottom_of(field.state);

        if (observe_state(field, state, query))
            return 0;

        for (const auto& entry : field.history) {
            apply_state(state, entry.modification);

            if (observe_state(field, state, query))
                return m_timeline->elapsed(entry.time);
        }

        return std::nullopt;
    }

    /**
     * @brief A counter together with what flows into it over game time.
     */
    struct Total {
        struct Step {
            std::uint64_t time;
            std::uint64_t sum; ///< Of the counter from then on.
        };

        struct Flow {
            std::uint64_t since;
            std::uint64_t every;
            std::uint64_t amount;
        };

        std::vector<Step> steps;
        std::vector<Flow> flows;

        static std::uint64_t add(std::uint64_t a, std::uint64_t b) {
            return a > std::numeric_limits<std::uint64_t>::max() - b ? std::numeric_limits<std::uint64_t>::max()
                                                                     : a + b;
        }

        std::uint64_t at(std::uint64_t time) const {
            std::uint64_t out = 0;

            for (const auto& step : steps) {
                if (step.time <= time)
                    out = step.sum;
            }

            for (const auto& flow : flows) {
                if (flow.since <= time)
                    out = add(out, (time - flow.since) / flow.every * flow.amount);
            }

            return out;
        }

        /// The first time at which the total is at least `value`, if that is not after `end`.
        std::optional<std::uint64_t> reaches(std::uint64_t value, std::uint64_t end) const {
            if (at(end) < value)
                return std::nullopt;

            std::uint64_t begin = 0;

            while (begin < end) {
                const auto middle = begin + (end - begin) / 2;

                if (at(middle) >= value)
                    end = middle;
                else
                    begin = middle + 1;
            }

            return end;
        }
    };

    Total read_total(jac::Object query) {
        const auto& field = m_fields[field_index(m_fields, query.get<std::string>("path"))];

        if (!field.timed || !std::holds_alternative<lvar::GCounter>(field.state))
            throw std::runtime_error("total requires a timed counter");

        Total out;
        auto state = bottom_of(field.state);

        for (const auto& entry : field.history) {
            apply_state(state, entry.modification);
            std::uint64_t sum = 0;

            for (const auto& contribution : std::get<lvar::GCounter>(state)._totals)
                sum = Total::add(sum, contribution.total);

            out.steps.push_back({.time = m_timeline->elapsed(entry.time), .sum = sum});
        }

        auto flows = query.get<jac::Array>("flows");
        const auto flow_count = detail::length(flows);

        for (std::uint32_t i = 0; i < flow_count; ++i) {
            auto flow = flows.get<jac::Object>(i);
            const auto every = detail::to_natural(flow.get<jac::Value>("every"));
            const auto amount = detail::to_natural(flow.get<jac::Value>("amount"));
            auto sources = flow.get<jac::Array>("sources");
            const auto source_count = detail::length(sources);

            if (every == 0)
                throw std::runtime_error("flow without a period");

            for (std::uint32_t j = 0; j < source_count; ++j) {
                if (const auto since = established_at(sources.get<jac::Object>(j)))
                    out.flows.push_back({.since = *since, .every = every, .amount = amount});
            }
        }

        return out;
    }

    static bool observe_state(const Field& field, const State& state, jac::Object query) {
        const auto kind = query.get<std::string>("kind");
        auto result = lvar::Observation::Invalid;

        if (const auto* set = std::get_if<lvar::FiniteSet>(&state); set && kind == "containsAll") {
            result = set->contains_all(member_indices(field, query.get<jac::Array>("value")));
        } else if (const auto* network = std::get_if<lvar::Network>(&state); network && kind == "connected") {
            result = network->connected(member_indices(field, query.get<jac::Array>("value")));
        } else if (const auto* levels = std::get_if<lvar::Levels>(&state); levels && kind == "reachedBy") {
            auto value = query.get<jac::Object>("value");
            result = levels->reached_by(detail::to_natural(value.get<jac::Value>("devices")),
                                        detail::to_natural(value.get<jac::Value>("level")));
        } else if (const auto* flag = std::get_if<lvar::Flag>(&state); flag && kind == "raised") {
            result = flag->raised();
        } else if (const auto* maximum = std::get_if<lvar::Maximum>(&state); maximum && kind == "atLeast") {
            result = maximum->at_least(detail::to_integer(query.get<jac::Value>("value")));
        } else if (const auto* counter = std::get_if<lvar::GCounter>(&state); counter && kind == "atLeast") {
            result = counter->at_least(detail::to_natural(query.get<jac::Value>("value")));
        }

        if (result == lvar::Observation::Invalid)
            throw std::runtime_error("invalid threshold");

        return result == lvar::Observation::Established;
    }

    /**
     * @brief Configured value of one choice, or empty if unset. Validated by the runtime.
     */
    std::string choice(const std::string& name) {
        auto configuration = parse(m_configuration);

        if (!configuration.isObject())
            throw std::runtime_error("device configuration must be an object");

        auto value = configuration.to<jac::Object>().get<jac::Value>(name);

        return value.isString() ? value.to<std::string>() : std::string{};
    }

    /**
     * @brief Evaluate a prebundled synchronous script.
     * @param name Source filename for diagnostics.
     */
    void eval(const std::string& code, const std::string& name) {
        m_machine->resetWatchdog();
        m_machine->eval(code, name);
    }

    jac::Value parse(const std::string& json) {
        auto value = jac::Value::fromJSON(m_machine->context(), json, "<tet>");

        if (JS_IsException(value.getVal()))
            throw m_machine->context().getException();

        return value;
    }

    void install_native_module(jac::Module& module) {
        jac::FunctionFactory ff(m_machine->context());

        // The allowed values are for the build probe; the runtime validates against them itself.
        module.addExport("choice", ff.newFunction([this](std::string name, jac::Value) { return choice(name); }));
        module.addExport("defineState", ff.newFunction([this](std::string json) { define_state(json); }));
        module.addExport("timed", ff.newFunction([this](std::string path) { mark_timed(path); }));
        module.addExport("observe", ff.newFunction([this](std::string json) { return observe(json); }));

        module.addExport("className", ff.newFunction([this](std::string name) {
            if (m_sealed || !m_role.empty())
                throw std::runtime_error("duplicate class");

            m_role = std::move(name);
        }));

        module.addExport("install", ff.newFunction([this](jac::Function input, jac::Function output) {
            if (m_sealed || m_dispatch || m_render)
                throw std::runtime_error("duplicate adapter");

            m_dispatch = std::move(input);
            m_render = std::move(output);
        }));
    }

    static std::size_t field_index(const std::vector<Field>& fields, const std::string& path) {
        const auto it = std::find_if(fields.begin(), fields.end(), [&](const Field& f) { return f.path == path; });

        if (it == fields.end())
            throw std::runtime_error("unknown field: " + path);

        return static_cast<std::size_t>(it - fields.begin());
    }

    static std::size_t member_index(const Field& field, const std::string& member) {
        const auto it = std::find(field.members.begin(), field.members.end(), member);

        if (it == field.members.end())
            throw std::runtime_error("unknown set member: " + member);

        return static_cast<std::size_t>(it - field.members.begin());
    }

    static std::vector<std::size_t> member_indices(const Field& field, jac::Array members) {
        std::vector<std::size_t> out;
        const auto count = detail::length(members);

        for (std::uint32_t i = 0; i < count; ++i)
            out.push_back(member_index(field, members.get<std::string>(i)));

        return out;
    }

    static void read_set_members(Field& field, jac::Array members) {
        if (detail::length(members) == 0 || detail::length(members) > detail::max_set_members)
            throw std::runtime_error("invalid set capacity");

        const auto count = detail::length(members);

        for (std::uint32_t i = 0; i < count; ++i) {
            auto member = members.get<std::string>(i);

            if (std::find(field.members.begin(), field.members.end(), member) != field.members.end())
                throw std::runtime_error("duplicate member");

            field.members.push_back(std::move(member));
        }
    }

    static Field read_field(jac::Object spec) {
        Field field;
        field.path = spec.get<std::string>("path");

        const auto kind = spec.get<std::string>("kind");

        if (kind == "set") {
            read_set_members(field, spec.get<jac::Array>("members"));
            field.state = lvar::FiniteSet{field.members.size()};
        } else if (kind == "flag") {
            field.state = lvar::Flag{};
        } else if (kind == "maximum") {
            const lvar::Maximum maximum{detail::to_integer(spec.get<jac::Value>("min")),
                                        detail::to_integer(spec.get<jac::Value>("max"))};
            if (!maximum.valid())
                throw std::runtime_error("invalid maximum bounds");

            field.state = maximum;
        } else if (kind == "counter") {
            field.state = lvar::GCounter{detail::to_natural(spec.get<jac::Value>("maxPerWriter"))};
        } else if (kind == "network") {
            read_set_members(field, spec.get<jac::Array>("members"));

            const lvar::Network network{field.members.size()};
            if (!network.valid())
                throw std::runtime_error("invalid network size");

            field.state = network;
        } else if (kind == "levels") {
            const lvar::Levels levels{detail::to_natural(spec.get<jac::Value>("max"))};
            if (!levels.valid())
                throw std::runtime_error("invalid level bound");

            field.state = levels;
        } else {
            throw std::runtime_error("unsupported LVar");
        }

        return field;
    }

    /// Two node indices, smaller one in the upper half, so that each link has one encoding.
    static std::uint64_t pack_pair(std::size_t a, std::size_t b) {
        return (static_cast<std::uint64_t>(std::min(a, b)) << 16) | std::max(a, b);
    }

    static bool is_canonical_pair(std::uint64_t value) {
        return (value >> 32) == 0 && (value >> 16) < (value & 0xFFFF);
    }

    static lvar::Change apply(std::vector<Field>& fields, const Modification& m, std::uint64_t time) {
        if (m.field >= fields.size())
            return lvar::Change::Invalid;

        if (!m.has_writer() && m.writer != 0)
            return lvar::Change::Invalid;

        auto& field = fields[m.field];

        if (!field.timed)
            return apply_state(field.state, m);

        auto state = field.state;
        const auto change = apply_state(state, m);

        // Nothing new, unless it happened before what made the state.
        if (change == lvar::Change::Invalid ||
            (change == lvar::Change::Unchanged && (field.history.empty() || field.history.back().time <= time)))
            return change;

        const auto order = [](const TimedModification& a, const TimedModification& b) {
            return std::tie(a.time, a.modification.kind, a.modification.writer, a.modification.value) <
                   std::tie(b.time, b.modification.kind, b.modification.writer, b.modification.value);
        };
        const TimedModification added{.modification = m, .time = time};
        field.history.insert(std::upper_bound(field.history.begin(), field.history.end(), added, order), added);

        // Keep only what changes the state in the order of time.
        field.state = bottom_of(field.state);
        std::erase_if(field.history, [&](const TimedModification& entry) {
            return apply_state(field.state, entry.modification) != lvar::Change::Changed;
        });

        return lvar::Change::Changed;
    }

    /// The empty state of the same definition.
    static State bottom_of(const State& state) {
        struct Visitor {
            State operator()(const lvar::Flag&) const {
                return lvar::Flag{};
            }

            State operator()(const lvar::FiniteSet& set) const {
                return lvar::FiniteSet{set._member_count};
            }

            State operator()(const lvar::Maximum& maximum) const {
                return lvar::Maximum{maximum._min, maximum._max};
            }

            State operator()(const lvar::GCounter& counter) const {
                return lvar::GCounter{counter._max_per_writer};
            }

            State operator()(const lvar::Network& network) const {
                return lvar::Network{network._leaders.size()};
            }

            State operator()(const lvar::Levels& levels) const {
                return lvar::Levels{levels._max};
            }
        };

        return std::visit(Visitor{}, state);
    }

    static lvar::Change apply_state(State& state, const Modification& m) {
        switch (m.kind) {
        case Modification::Kind::Include:
            if (auto* set = std::get_if<lvar::FiniteSet>(&state); set && m.value < set->_member_count)
                return set->include(static_cast<std::size_t>(m.value));

            break;

        case Modification::Kind::Raise:
            if (auto* flag = std::get_if<lvar::Flag>(&state); flag && m.value == 1)
                return flag->raise();

            break;

        case Modification::Kind::Advance:
            if (auto* maximum = std::get_if<lvar::Maximum>(&state))
                return maximum->advance_to(std::bit_cast<std::int64_t>(m.value));

            break;

        case Modification::Kind::Counter:
            if (auto* counter = std::get_if<lvar::GCounter>(&state))
                return counter->apply({.writer = m.writer, .total = m.value});

            break;

        case Modification::Kind::Add:
            if (auto* counter = std::get_if<lvar::GCounter>(&state))
                return counter->add({.writer = m.writer, .total = m.value});

            break;

        case Modification::Kind::Connect:
            if (auto* network = std::get_if<lvar::Network>(&state); network && is_canonical_pair(m.value))
                return network->connect(static_cast<std::size_t>(m.value >> 16),
                                        static_cast<std::size_t>(m.value & 0xFFFF));

            break;

        case Modification::Kind::Reach:
            if (auto* levels = std::get_if<lvar::Levels>(&state))
                return levels->reach({.writer = m.writer, .level = m.value});

            break;
        }

        return lvar::Change::Invalid;
    }

    static Modification read_operation(const std::vector<Field>& staged, jac::Object op, std::uint64_t writer,
                                       bool amounts) {
        const auto index = field_index(staged, op.get<std::string>("path"));
        const auto& field = staged[index];
        const auto kind = op.get<std::string>("kind");

        Modification m{
            .field = static_cast<std::uint16_t>(index), .kind = Modification::Kind::Raise, .value = 1, .writer = 0};

        if (kind == "include") {
            m.kind = Modification::Kind::Include;
            m.value = member_index(field, op.get<std::string>("value"));
        } else if (kind == "raise") {
            m.kind = Modification::Kind::Raise;
        } else if (kind == "advanceTo") {
            m.kind = Modification::Kind::Advance;
            m.value = std::bit_cast<std::uint64_t>(detail::to_integer(op.get<jac::Value>("value")));
        } else if (kind == "add") {
            const auto* counter = std::get_if<lvar::GCounter>(&field.state);

            if (!counter)
                throw std::runtime_error("add requires a counter");

            const auto amount = detail::to_natural(op.get<jac::Value>("value"));
            const auto prepared = counter->prepare_add(writer, amount);

            if (!prepared)
                throw std::runtime_error("counter overflow");

            m.kind = amounts ? Modification::Kind::Add : Modification::Kind::Counter;
            m.value = amounts ? amount : prepared->total;
            m.writer = writer;
        } else if (kind == "connect") {
            const auto nodes = member_indices(field, op.get<jac::Array>("value"));

            if (nodes.size() != 2)
                throw std::runtime_error("connect requires two nodes");

            m.kind = Modification::Kind::Connect;
            m.value = pack_pair(nodes[0], nodes[1]);
        } else if (kind == "reach") {
            m.kind = Modification::Kind::Reach;
            m.value = detail::to_natural(op.get<jac::Value>("value"));
            m.writer = writer;
        } else {
            throw std::runtime_error("unsupported operation");
        }

        return m;
    }

    static void append_snapshot(std::vector<Modification>& out, std::uint16_t id, const State& state) {
        if (const auto* set = std::get_if<lvar::FiniteSet>(&state)) {
            for (std::size_t member = 0; member < set->_member_count; ++member) {
                if (set->contains(member))
                    out.push_back({.field = id, .kind = Modification::Kind::Include, .value = member, .writer = 0});
            }
        } else if (const auto* flag = std::get_if<lvar::Flag>(&state)) {
            if (flag->raised() == lvar::Observation::Established)
                out.push_back({.field = id, .kind = Modification::Kind::Raise, .value = 1, .writer = 0});
        } else if (const auto* maximum = std::get_if<lvar::Maximum>(&state)) {
            out.push_back({.field = id,
                           .kind = Modification::Kind::Advance,
                           .value = std::bit_cast<std::uint64_t>(maximum->_value),
                           .writer = 0});
        } else if (const auto* counter = std::get_if<lvar::GCounter>(&state)) {
            for (const auto& entry : counter->_totals)
                out.push_back(
                    {.field = id, .kind = Modification::Kind::Counter, .value = entry.total, .writer = entry.writer});
        } else if (const auto* network = std::get_if<lvar::Network>(&state)) {
            for (std::size_t i = 0; i < network->_leaders.size(); ++i) {
                if (network->_leaders[i] != i)
                    out.push_back({.field = id,
                                   .kind = Modification::Kind::Connect,
                                   .value = pack_pair(network->_leaders[i], i),
                                   .writer = 0});
            }
        } else if (const auto* levels = std::get_if<lvar::Levels>(&state)) {
            for (const auto& entry : levels->_entries)
                out.push_back(
                    {.field = id, .kind = Modification::Kind::Reach, .value = entry.level, .writer = entry.writer});
        }
    }
};

} // namespace bricks::tet
