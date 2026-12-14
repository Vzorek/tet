#include "engine.hpp"
#include "bricks/admin/core.hpp"
#include "bricks/admin/root.hpp"
#include "bricks/tet/game/js_game.hpp"
#include "bricks/tet/journal_sizes.hpp"
#include "support/recording_hardware.hpp"
#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <cmath>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
namespace schwi = bricks::schwi;
using bricks::tet::simulator::CardConfig;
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

/// A card of scenario.json: on its own, or among those of the device `carrier`.
CardConfig card_value(const val& card, std::optional<std::size_t> carrier) {
    CardConfig config;
    config.name = string_or(card, "name", "");
    config.class_name = string_or(card, "className", "");
    const auto model = string_or(card, "model", "NTAG215");

    if (model != "NTAG213" && model != "NTAG215" && model != "NTAG216")
        throw std::invalid_argument("a card's model is NTAG213, NTAG215 or NTAG216");

    config.pages = model == "NTAG213" ? 45 : model == "NTAG215" ? 135 : 231;
    const auto colour = integer_or(card, "colour", 0), marking = integer_or(card, "marking", 0);

    if (colour > 255 || marking > 65535)
        throw std::invalid_argument("a card's colour is 0 to 255, and its marking 0 to 65535");

    config.colour = static_cast<std::uint8_t>(colour);
    config.marking = static_cast<std::uint16_t>(marking);
    config.values = values_or_none(card);
    config.carrier = carrier;
    return config;
}

/// The cards in `object["cards"]`, if any, to `out`.
void cards_of(const val& object, std::optional<std::size_t> carrier, std::vector<CardConfig>& out) {
    if (!has(object, "cards"))
        return;

    const auto cards = object["cards"];

    if (!val::global("Array").call<bool>("isArray", cards))
        throw std::invalid_argument("cards must be an array");

    for (unsigned i = 0; i < cards["length"].as<unsigned>(); ++i)
        out.push_back(card_value(cards[i], carrier));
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
    scenario.tick_ms = integer_or(object, "tickMs", 0);
    scenario.session = scenario.record = !has(object, "admin") || !object["admin"].as<bool>();
    scenario.trace = scenario.record && (!has(object, "trace") || object["trace"].as<bool>());
    scenario.delivery_delay_ms = integer_or(object, "deliveryDelayMs", 2);
    if (number_or(object, "loss", 0) != 0)
        throw std::invalid_argument("the default Schwi radio has no loss parameter; use range and movement");

    // The game's values: numbers, and lists of names for `setup.names`.
    if (has(object, "values")) {
        const auto values = object["values"];
        const auto keys = val::global("Object").call<val>("keys", values);
        auto numbers = val::object();

        for (unsigned i = 0; i < keys["length"].as<unsigned>(); ++i) {
            const auto key = keys[i].as<std::string>();

            if (!val::global("Array").call<bool>("isArray", values[key])) {
                numbers.set(key, values[key]);
                continue;
            }

            auto& list = scenario.names.emplace_back(key, std::vector<std::string>{});
            for (unsigned at = 0; at < values[key]["length"].as<unsigned>(); ++at)
                list.second.push_back(values[key][at].as<std::string>());
        }

        auto only = val::object();
        only.set("values", numbers);
        scenario.values = values_or_none(only);
    }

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
        // False: the device starts switched off. Not a field of scenario.json, which says `joinsAt`: Studio and `tet test` set it from that.
        config.on = !has(device, "on") || device["on"].as<bool>();
        config.device = !has(device, "device") || device["device"].as<bool>();
        config.x = number_or(device, "x", 0);
        config.y = number_or(device, "y", 0);
        config.identifier = string_or(device, "identifier", "");
        if (has(device, "mac"))
            config.mac = mac_value(device["mac"].as<std::string>());

        config.values = values_or_none(device);
        scenario.devices.push_back(std::move(config));
    }

    // The loose cards first, then each device's in their order: as `readFrame` lists them.
    cards_of(object, std::nullopt, scenario.cards);

    for (unsigned i = 0; i < count; ++i)
        cards_of(devices[i], i, scenario.cards);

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

    /// `{outcome, applied, refused}` of card `card` held to `device` (`Engine::present`).
    val present(unsigned card, unsigned device, const std::string& input) {
        return browser_call([&] {
            const auto presented = engine->present(card, device, input);
            auto out = val::object();
            out.set("outcome", presented.outcome);
            out.set("applied", presented.applied);
            out.set("refused", presented.refused);
            return out;
        });
    }

    void withdraw(unsigned card) {
        browser_call([&] { engine->withdraw(card); });
    }

    double command(const std::string& line) {
        return browser_call([&] { return static_cast<double>(engine->command(line)); });
    }

    std::string readFrame() const {
        return browser_call([&] { return engine->read_frame(); });
    }

    std::string exportTrace() const {
        return browser_call([&] { return engine->export_trace(); });
    }

    std::string coverage() const {
        return browser_call([&] { return engine->coverage(); });
    }

  private:
    std::unique_ptr<Engine> engine;
    SimulatedRoot root{*engine};
    bricks::admin::RootProxy proxy{root};
};

std::string inspect_package(const std::string& hex) {
    return browser_call([&] { return Engine::inspect_package(Engine::decode_hex(hex)); });
}

/// The bytes of the journal a simulated device of `device_type` has, the root's if it is the `root` of a game that requires
/// a `full` one (`journal_sizes::journal_bytes`).
double journal_bytes(const std::string& device_type, bool root, bool full) {
    return static_cast<double>(bricks::tet::journal_sizes::journal_bytes(
        device_type, root, full ? bricks::tet::RootType::Full : bricks::tet::RootType::Partial));
}
} // namespace

namespace {
/// What a render reads at the start of a game, before it heard anybody: 0 everywhere.
class NothingHeard final : public bricks::tet::bayou::Reads {
  public:
    std::uint32_t lvar(std::uint32_t, std::uint32_t) const override {
        return 0;
    }

    std::uint32_t neighborhood(bricks::tet::bayou::Observation, std::uint32_t,
                               const bricks::tet::bayou::NeighborQuery&) const override {
        return 0;
    }

    std::optional<std::int32_t> shared(std::uint32_t) const override {
        return 0;
    }

    std::uint32_t physical(std::uint32_t) const override {
        return 0;
    }
};

/// Loads classes, each `[logic, adapter, names]` with "" for no adapter, in one engine of `arena_bytes`, in order, as a
/// device does its guests and then its own, then renders once each that has a render, from its initial state (zeros where
/// the setup would give a value) with nothing heard and the setup names `names` (a line per list, its setup key and its
/// names separated by tabs, adapter-core.ts `checkNames`), on a fake board of `device_type`'s render API, as the device
/// binds it, every type's for ""; the error, or "". A render's error begins with `render: `.
/// Setup names as `load_logic` takes them: a line per list, its setup key and its names separated by tabs.
std::vector<bricks::tet::Setup::Names> setup_names(const std::string& text) {
    std::vector<bricks::tet::Setup::Names> out;
    std::istringstream lines(text);

    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::string word;
        if (!std::getline(words, word, '\t'))
            continue;

        auto& list = out.emplace_back(bricks::tet::Setup::Names{.key = static_cast<std::uint32_t>(std::stoul(word))});
        while (std::getline(words, word, '\t'))
            list.names.push_back(word);
    }

    return out;
}

std::string load_logic(const val& classes, std::uint32_t arena_bytes, const std::string& device_type) {
    using Game = bricks::tet::bayou::SessionGame;
    std::vector<std::unique_ptr<Game>> loaded;
    std::vector<std::vector<bricks::tet::Setup::Names>> names;

    try {
        const auto engine = std::make_shared<bricks::tet::bayou::JsEngine>(arena_bytes);

        for (unsigned i = 0; i < classes["length"].as<unsigned>(); ++i) {
            const auto logic = classes[i][0].as<std::string>(), adapter = classes[i][1].as<std::string>();
            loaded.push_back(std::make_unique<Game>(
                Game::CodeReader([&] { return logic; }),
                adapter.empty() ? Game::CodeReader() : Game::CodeReader([&] { return adapter; }), engine));
            names.push_back(setup_names(classes[i]["length"].as<unsigned>() > 2 ? classes[i][2].as<std::string>() : ""));
        }
    } catch (const std::exception& error) {
        return error.what();
    }

    try {
        for (std::size_t i = 0; i < loaded.size(); ++i) {
            const auto& game = loaded[i];
            if (!game->has_renderer())
                continue;

            game->setup_names(names[i]);

            Game::State state{};

            try {
                state = game->initial();
            } catch (const std::runtime_error&) {
                // A value only a setup row gives: zeros.
            }

            const NothingHeard reads;
            bricks::tet::test::GenericHardware board;
            board._device_type = device_type;
            game->bind([&](bricks::tet::RenderApi& api) { board.bind(api); });
            game->render(state, {}, {}, {}, 0, &reads);
        }

        return {};
    } catch (const std::exception& error) {
        return std::string("render: ") + error.what();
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
        .function("present", &TetSimulator::present)
        .function("withdraw", &TetSimulator::withdraw)
        .function("command", &TetSimulator::command)
        .function("readFrame", &TetSimulator::readFrame)
        .function("exportTrace", &TetSimulator::exportTrace)
        .function("coverage", &TetSimulator::coverage);
    emscripten::function("adminExecute", &admin_execute);
    emscripten::function("inspectPackage", &inspect_package);
    emscripten::function("journalBytes", &journal_bytes);
    emscripten::function("loadLogic", &load_logic);
}
