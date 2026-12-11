#include "engine.hpp"
#include "bricks/admin/core.hpp"
#include "bricks/admin/root.hpp"
#include "bricks/tet/bayou/session.hpp"
#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <cmath>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
namespace schwi = bricks::schwi;
using bricks::tet::simulator::DeviceConfig;
using bricks::tet::simulator::Engine;
using bricks::tet::simulator::Scenario;
using bricks::tet::simulator::Values;
using emscripten::val;

bool has(const val& object, const char* key) {
    return !object[key].isUndefined() && !object[key].isNull();
}

std::string string_or(const val& object, const char* key, const std::string& fallback) {
    return has(object, key) ? object[key].as<std::string>() : fallback;
}

double number_or(const val& object, const char* key, double fallback) {
    if (!has(object, key))
        return fallback;

    if (object[key].typeOf().as<std::string>() != "number")
        throw std::invalid_argument(std::string(key) + " must be a number");

    const auto value = object[key].as<double>();
    if (!std::isfinite(value))
        throw std::invalid_argument(std::string(key) + " must be finite");

    return value;
}

std::uint32_t integer_or(const val& object, const char* key, std::uint32_t fallback) {
    const auto value = number_or(object, key, fallback);
    if (value < 0 || value > 4294967295.0 || std::floor(value) != value)
        throw std::invalid_argument(std::string(key) + " must be a u32 integer");

    return static_cast<std::uint32_t>(value);
}

Values values_or_none(const val& object) {
    Values out;

    if (!has(object, "values"))
        return out;

    const auto values = object["values"];
    const auto keys = val::global("Object").call<val>("keys", values);
    const auto count = keys["length"].as<unsigned>();

    if (count > 64)
        throw std::invalid_argument("there are at most 64 setup values");

    for (unsigned i = 0; i < count; ++i) {
        const auto key = keys[i].as<std::string>();
        out.emplace_back(key, integer_or(values, key.c_str(), 0));
    }

    return out;
}

std::uint64_t mac_value(const std::string& text) {
    std::string compact;
    for (const char c : text)
        if (c != ':' && c != '-')
            compact += c;

    if (compact.size() != 12)
        throw std::invalid_argument("MAC must contain twelve hex digits");

    const auto bytes = Engine::decode_hex(compact);
    std::uint64_t out = 0;
    for (const auto byte : bytes)
        out = out * 256 + byte;

    return out;
}

Scenario parse_scenario(const std::string& json) {
    if (json.size() > 1'000'000)
        throw std::invalid_argument("scenario JSON is too large");

    const auto object = val::global("JSON").call<val>("parse", json);
    Scenario scenario;
    scenario.seed = integer_or(object, "seed", 1);
    scenario.range = number_or(object, "range", 15);
    scenario.touch = number_or(object, "touch", 0);
    scenario.near = number_or(object, "near", 0);
    scenario.poll_ms = integer_or(object, "pollMs", 20);
    scenario.session = scenario.record = !has(object, "admin") || !object["admin"].as<bool>();
    scenario.delivery_delay_ms = integer_or(object, "deliveryDelayMs", 2);
    if (number_or(object, "loss", 0) != 0)
        throw std::invalid_argument("the default Schwi radio has no loss parameter; use range and movement");

    scenario.values = values_or_none(object);
    const auto devices = object["devices"];
    if (!val::global("Array").call<bool>("isArray", devices))
        throw std::invalid_argument("scenario.devices must be an array");

    const auto count = devices["length"].as<unsigned>();
    if (count < 1 || count > 64)
        throw std::invalid_argument("a scenario needs 1 to 64 devices");

    for (unsigned i = 0; i < count; ++i) {
        const auto device = devices[i];
        DeviceConfig config;
        config.name = string_or(device, "name", "");
        config.class_name = string_or(device, "className", "");
        config.device_type = string_or(device, "deviceType", "generic");
        config.on = !has(device, "on") || device["on"].as<bool>();
        config.x = number_or(device, "x", 0);
        config.y = number_or(device, "y", 0);
        if (has(device, "mac"))
            config.mac = mac_value(device["mac"].as<std::string>());

        config.values = values_or_none(device);
        scenario.devices.push_back(std::move(config));
    }

    return scenario;
}

schwi::MovementRange range_value(const val& object) {
    return {.min = number_or(object, "min", 0), .max = number_or(object, "max", 0)};
}

std::vector<schwi::ObjectiveTransition> transitions_value(const val& list) {
    std::vector<schwi::ObjectiveTransition> out;

    for (unsigned i = 0; i < list["length"].as<unsigned>(); ++i)
        out.push_back({.target = integer_or(list[i], "target", 0), .weight = number_or(list[i], "weight", 1)});

    return out;
}

/// Schwi's `ObjectiveMovement`, named as in JavaScript. Its strategy is called with the objective only.
schwi::ObjectiveMovement movement_value(const val& object) {
    schwi::ObjectiveMovement out;

    for (unsigned i = 0; i < object["objectives"]["length"].as<unsigned>(); ++i) {
        const auto objective = object["objectives"][i];
        const auto at = objective["position"];
        out.objectives.push_back({.position = {.x = number_or(at, "x", 0), .y = number_or(at, "y", 0)},
                                  .dwell_seconds = range_value(objective["dwellSeconds"]),
                                  .transitions = transitions_value(objective["transitions"])});
    }

    out.initial_objective = integer_or(object, "initialObjective", 0);
    out.speed = range_value(object["speed"]);

    if (has(object, "strategy"))
        out.strategy = [strategy = object["strategy"]](const auto&, auto, std::size_t objective, auto) {
            return transitions_value(strategy(static_cast<unsigned>(objective)));
        };

    return out;
}

// Translate native validation failures to ordinary JS Errors with useful messages.
template <typename Function> auto browser_call(Function&& call) -> decltype(call()) {
    try {
        return call();
    } catch (const std::exception& error) {
        val::global("Error").new_(std::string(error.what())).throw_();
    }
}

/// The simulated root as the organizer's admin reaches it: its console, behind the admin's own proxy.
class SimulatedRoot : public bricks::admin::RootConsole {
  public:
    explicit SimulatedRoot(Engine& engine) : m_engine(engine) {}

    std::string exchange(std::string_view command) override {
        return m_engine.console(std::string(command));
    }

    std::string listing(std::string_view command, std::vector<std::string>& lines) override {
        std::istringstream reply(exchange(command));
        std::string last;

        for (std::string line; std::getline(reply, line); last = line)
            if (!last.empty())
                lines.push_back(last);

        return last;
    }

    void resync() override {}

  private:
    Engine& m_engine;
};

/// One command of the admin's workspace, as its Wasm build answers it.
std::string admin_execute(const std::string& snapshot, const std::string& command) {
    return browser_call([&] { return bricks::admin::response(bricks::admin::execute(snapshot, command)); });
}

class TetSimulator {
  public:
    TetSimulator(const std::string& hex, const std::string& scenario)
        : engine(browser_call(
              [&] { return std::make_unique<Engine>(Engine::decode_hex(hex), parse_scenario(scenario)); })) {}
    void advanceTo(double ms) {
        browser_call([&] { engine->advance_to(ms); });
    }

    bool dispatch(unsigned device, const std::string& input) {
        return browser_call([&] { return engine->dispatch(device, input); });
    }

    void move(unsigned device, double x, double y) {
        browser_call([&] { engine->move(device, x, y); });
    }

    /// What the admin's service answers to POST /api/root.
    val askRoot(const std::string& form) {
        return browser_call([&] {
            const auto result = proxy.execute(form);
            auto out = val::object();
            out.set("status", result.status);
            out.set("body", result.body);
            return out;
        });
    }

    void power(unsigned device, bool on) {
        browser_call([&] { engine->power(device, on); });
    }

    void reading(unsigned device, const std::string& name, int value) {
        browser_call([&] { engine->reading(device, name, value); });
    }

    void startObjectiveMovement(unsigned device, const val& movement) {
        browser_call([&] {
            engine->start_objective_movement(
                device, movement_value(movement), [reached = movement["onObjectiveReached"]](std::size_t objective) {
                    reached(static_cast<unsigned>(objective));
                });
        });
    }

    void takeOver(unsigned device, bool taken) {
        browser_call([&] { engine->take_over(device, taken); });
    }

    void command(const std::string& name) {
        browser_call([&] { engine->command(name); });
    }

    std::string readFrame() const {
        return browser_call([&] { return engine->read_frame(); });
    }

    std::string exportTrace() const {
        return browser_call([&] { return engine->export_trace(); });
    }

  private:
    std::unique_ptr<Engine> engine;
    SimulatedRoot root{*engine};
    bricks::admin::RootProxy proxy{root};
};

std::string inspect_package(const std::string& hex) {
    return browser_call([&] { return Engine::inspect_package(Engine::decode_hex(hex)); });
}
} // namespace

namespace {
/// Loads classes, each `[logic, adapter]` with "" for no adapter, in one engine of `arena_bytes`, in order, as a device
/// does its guests and then its own; the error, or "".
std::string load_logic(const val& classes, std::uint32_t arena_bytes) {
    using Game = bricks::tet::bayou::SessionGame;

    try {
        const auto engine = std::make_shared<bricks::tet::bayou::JsEngine>(arena_bytes);
        std::vector<std::unique_ptr<Game>> loaded;

        for (unsigned i = 0; i < classes["length"].as<unsigned>(); ++i) {
            const auto logic = classes[i][0].as<std::string>(), adapter = classes[i][1].as<std::string>();
            loaded.push_back(std::make_unique<Game>(
                Game::CodeReader([&] { return logic; }),
                adapter.empty() ? Game::CodeReader() : Game::CodeReader([&] { return adapter; }), engine));
        }

        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}
} // namespace

EMSCRIPTEN_BINDINGS(tet_simulator) {
    emscripten::class_<TetSimulator>("TetSimulator")
        .constructor<const std::string&, const std::string&>()
        .function("advanceTo", &TetSimulator::advanceTo)
        .function("dispatch", &TetSimulator::dispatch)
        .function("move", &TetSimulator::move)
        .function("askRoot", &TetSimulator::askRoot)
        .function("power", &TetSimulator::power)
        .function("reading", &TetSimulator::reading)
        .function("startObjectiveMovement", &TetSimulator::startObjectiveMovement)
        .function("takeOver", &TetSimulator::takeOver)
        .function("command", &TetSimulator::command)
        .function("readFrame", &TetSimulator::readFrame)
        .function("exportTrace", &TetSimulator::exportTrace);
    emscripten::function("adminExecute", &admin_execute);
    emscripten::function("inspectPackage", &inspect_package);
    emscripten::function("loadLogic", &load_logic);
}
