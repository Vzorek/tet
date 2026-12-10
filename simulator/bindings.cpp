#include "engine.hpp"
#include "bricks/tet/bayou/session.hpp"
#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using bricks::tet::simulator::DeviceConfig;
using bricks::tet::simulator::Engine;
using bricks::tet::simulator::Scenario;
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
    scenario.poll_ms = integer_or(object, "pollMs", 20);
    scenario.delivery_delay_ms = integer_or(object, "deliveryDelayMs", 2);
    if (number_or(object, "loss", 0) != 0)
        throw std::invalid_argument("the default Schwi radio has no loss parameter; use range and movement");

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
        config.x = number_or(device, "x", 0);
        config.y = number_or(device, "y", 0);
        if (has(device, "mac"))
            config.mac = mac_value(device["mac"].as<std::string>());

        if (has(device, "values")) {
            const auto values = device["values"];
            const auto keys = val::global("Object").call<val>("keys", values);
            const auto key_count = keys["length"].as<unsigned>();
            if (key_count > 64)
                throw std::invalid_argument("a setup row has at most 64 keys");

            for (unsigned k = 0; k < key_count; ++k) {
                const auto key = keys[k].as<std::string>();
                config.values.emplace_back(key, integer_or(values, key.c_str(), 0));
            }
        }

        scenario.devices.push_back(std::move(config));
    }

    return scenario;
}

// Translate native validation failures to ordinary JS Errors with useful messages.
template <typename Function> auto browser_call(Function&& call) -> decltype(call()) {
    try {
        return call();
    } catch (const std::exception& error) {
        val::global("Error").new_(std::string(error.what())).throw_();
    }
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
        .function("command", &TetSimulator::command)
        .function("readFrame", &TetSimulator::readFrame)
        .function("exportTrace", &TetSimulator::exportTrace);
    emscripten::function("inspectPackage", &inspect_package);
    emscripten::function("loadLogic", &load_logic);
}
