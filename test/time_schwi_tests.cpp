// Thresholds over game time: the same on every device, whatever it heard when.
#include "bricks/tet/runner.hpp"
#include "support/walking_field.hpp"
#include "pump-house/package.hpp"
#include <algorithm>
#include <iostream>
#include <set>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Envelope;
using bricks::tet::Modification;
using bricks::tet::Node;
using bricks::tet::Runner;
using bricks::tet::Timeline;
using Policy = bricks::tet::Package::PausedEvents;

enum : std::uint16_t { Boiler, Running, Water };

struct Event {
    std::uint64_t origin;
    std::uint64_t sequence;
    std::uint64_t time;
    std::uint16_t field;
    std::uint64_t value; ///< Pump, or amount of water.
};

/// The rules of the game, second by second, from events sorted by time.
struct Model {
    std::vector<Event> events;
    Timeline timeline;
    Policy policy;

    bool counts(const Event& e) const {
        return policy == Policy::Keep || timeline.running_at(e.time);
    }

    /// Game time of the first matching event.
    std::optional<std::uint64_t> first(std::uint16_t field, std::uint64_t value) const {
        std::optional<std::uint64_t> out;

        for (const auto& e : events) {
            if (e.field == field && (field == Boiler || e.value == value) && counts(e)) {
                const auto time = timeline.elapsed(e.time);
                out = out ? std::min(*out, time) : time;
            }
        }

        return out;
    }

    std::uint64_t water(std::uint64_t game_time) const {
        std::uint64_t out = 0;

        for (const auto& e : events) {
            if (e.field == Water && counts(e) && timeline.elapsed(e.time) <= game_time)
                out += e.value;
        }

        for (const std::uint64_t pump : {0, 1}) {
            const auto since = first(Running, pump);

            if (since && *since <= game_time)
                out += (game_time - *since) / 10'000 * 2;
        }

        return out;
    }

    /// When the tank is first full, by looking at every moment at which it can change.
    std::optional<std::uint64_t> full(std::uint64_t until) const {
        std::set<std::uint64_t> moments{0};

        for (const auto& e : events)
            moments.insert(timeline.elapsed(e.time));

        for (const std::uint64_t pump : {0, 1}) {
            if (const auto since = first(Running, pump)) {
                for (auto t = *since; t <= until; t += 10'000)
                    moments.insert(t);
            }
        }

        for (const auto moment : moments) {
            if (moment <= until && water(moment) >= 40)
                return moment;
        }

        return std::nullopt;
    }

    std::string shows(std::uint64_t now) const {
        const auto boolean = [](bool b) { return std::string(b ? "true" : "false"); };
        const auto game_time = timeline.elapsed(now);
        const auto lit = first(Boiler, 0);
        const auto filled = full(game_time);
        const bool hot = lit && *lit + 60'000 <= game_time;
        const bool steam = hot && filled && std::max(*filled, *lit + 60'000) + 20'000 <= game_time;

        return R"({"half":)" + boolean(water(game_time) >= 20) + R"(,"full":)" + boolean(water(game_time) >= 40) +
               R"(,"hot":)" + boolean(hot) + R"(,"steam":)" + boolean(steam) + R"(,"evening":)" +
               boolean(game_time >= 600'000) + "}";
    }
};

const bricks::tet::Package& game() {
    static const auto out = bricks::tet::decode_package(pump_house_package::package);
    return out;
}

/// A gauge over its own flash, fed with envelopes.
struct Gauge {
    esp_partition_t flash{32 * 4096};
    std::unique_ptr<bricks::chronicler::Chronicler> log;
    std::unique_ptr<bricks::tet::Journal> journal;
    std::unique_ptr<Runner> runner;
    Policy policy;
    Timeline timeline;

    Gauge(Policy p, Timeline t) : policy(p), timeline(std::move(t)) {
        boot();
    }

    void boot() {
        runner.reset();
        journal.reset();
        log.reset();
        log = std::make_unique<bricks::chronicler::Chronicler>(
            bricks::chronicler::Chronicler::load_or_create(&flash, 1, false));
        journal = std::make_unique<bricks::tet::Journal>(*log, &flash);
        runner = std::make_unique<Runner>(*journal, 1, 2, 99, game().bundle("gauge", "example-board").code, "{}",
                                          "gauge", 1400, policy, timeline);
    }

    std::uint64_t schema() const {
        return bricks::tet::detail::schema_hash(game().schema);
    }

    /// Totals for games that keep events, amounts for those that discard.
    void receive(const Event& e, const std::vector<Event>& all) {
        Modification m{.field = e.field, .kind = Modification::Kind::Raise, .value = 1, .writer = 0};

        if (e.field == Running) {
            m.kind = Modification::Kind::Include;
            m.value = e.value;
        } else if (e.field == Water) {
            m.kind = policy == Policy::Discard ? Modification::Kind::Add : Modification::Kind::Counter;
            m.value = e.value;
            m.writer = e.origin;

            if (policy == Policy::Keep) {
                for (const auto& other : all)
                    m.value += other.origin == e.origin && other.field == Water && other.sequence < e.sequence
                                   ? other.value
                                   : 0;
            }
        }

        const Envelope record{.kind = Envelope::Kind::Modifications,
                              .run = 1,
                              .definition = 2,
                              .origin = e.origin,
                              .sequence = e.sequence,
                              .schema = schema(),
                              .modifications = {m},
                              .seen = {},
                              .time = e.time};
        require(runner->receive(encode(record)) == Runner::Receive::Accepted, "the event must be accepted");
    }

    std::string shows(std::uint64_t now) {
        return runner->render(false, now);
    }
};

std::vector<Event> random_events(std::mt19937_64& random, std::uint64_t end) {
    std::vector<Event> out;

    for (std::uint64_t origin = 1; origin <= 4; ++origin) {
        std::vector<std::uint64_t> times;

        for (std::uint64_t i = random() % 7; i > 0; --i)
            times.push_back(1000 + random() % end);

        std::ranges::sort(times);

        for (std::uint64_t i = 0; i < times.size(); ++i) {
            const auto field = static_cast<std::uint16_t>(random() % 3);
            out.push_back({.origin = origin,
                           .sequence = i + 1,
                           .time = times[i],
                           .field = field,
                           .value = field == Running ? random() % 2 : 1 + random() % 6});
        }
    }

    return out;
}

Timeline random_timeline(std::mt19937_64& random) {
    Timeline out;
    std::uint64_t time = 1000;

    for (std::uint64_t i = 1 + random() % 5; i > 0; --i) {
        out.toggle(time);
        time += 5000 + random() % 120'000;
    }

    return out;
}

/// Any order of arrival, with restarts, checkpoints and a timeline learned late.
void the_same_for_every_order(Policy policy) {
    std::mt19937_64 random(policy == Policy::Keep ? 1 : 2);
    std::set<std::string> seen;

    for (int round = 0; round < 150; ++round) {
        const auto timeline = random_timeline(random);
        Model model{.events = random_events(random, 300'000), .timeline = timeline, .policy = policy};
        auto early = timeline;

        if (round % 3 == 0)
            early._boundaries.resize(1 + random() % early._boundaries.size());

        Gauge gauge(policy, early);
        auto order = model.events;
        std::ranges::shuffle(order, random);

        for (std::size_t i = 0; i < order.size(); ++i) {
            gauge.receive(order[i], model.events);

            if (random() % 6 == 0)
                gauge.runner->checkpoint();

            if (random() % 6 == 0)
                gauge.boot();
        }

        gauge.timeline = timeline;
        gauge.runner->set_timeline(timeline);

        for (int i = 0; i < 12; ++i) {
            const auto now = 1000 + random() % 900'000;
            const auto expected = model.shows(now);
            require(gauge.shows(now) == expected, "a device shows what follows from events and time alone");
            seen.insert(expected);
        }

        gauge.boot();
        require(gauge.shows(500'000) == model.shows(500'000), "also after a restart");
    }

    require(seen.size() >= 8, "the cases must be diverse");
}

/// With the same timeline, neither time nor another event ever takes anything back.
void nothing_is_taken_back(Policy policy) {
    std::mt19937_64 random(3);

    for (int round = 0; round < 60; ++round) {
        const auto timeline = random_timeline(random);
        const auto events = random_events(random, 300'000);
        Gauge gauge(policy, timeline);
        std::map<std::uint64_t, std::string> before;

        const auto grows = [](const std::string& from, const std::string& to) {
            for (const auto* name : {"half", "full", "hot", "steam", "evening"}) {
                const auto mark = "\"" + std::string(name) + "\":true";

                if (from.find(mark) != std::string::npos && to.find(mark) == std::string::npos)
                    return false;
            }

            return true;
        };
        auto order = events;
        std::ranges::shuffle(order, random);

        for (std::size_t i = 0; i <= order.size(); ++i) {
            std::string previous;

            for (std::uint64_t now = 0; now <= 700'000; now += 35'000) {
                const auto text = gauge.shows(now);
                require(grows(previous, text), "time must not take anything back");
                require(!before.contains(now) || grows(before[now], text), "nor must an event");
                before[now] = previous = text;
            }

            if (i < order.size())
                gauge.receive(order[i], events);
        }
    }
}

void exact_moments() {
    Timeline timeline;
    timeline.toggle(10'000);
    timeline.toggle(70'000);
    timeline.toggle(100'000);
    require(timeline.elapsed(5000) == 0 && timeline.elapsed(10'000) == 0 && timeline.elapsed(30'000) == 20'000 &&
                timeline.elapsed(80'000) == 60'000 && timeline.elapsed(100'000) == 60'000 &&
                timeline.elapsed(130'000) == 90'000,
            "game time stands still during pauses");

    Gauge gauge(Policy::Discard, timeline);
    const std::vector<Event> events{{.origin = 1, .sequence = 1, .time = 20'000, .field = Boiler, .value = 0},
                                    {.origin = 2, .sequence = 1, .time = 20'000, .field = Running, .value = 0}};
    gauge.receive(events[0], events);
    const auto has = [&](std::uint64_t now, const char* name) {
        return gauge.shows(now).find("\"" + std::string(name) + "\":true") != std::string::npos;
    };
    // Lit at game time 10 s, so hot at 70 s, which is 10 s after the second start.
    require(!has(109'999, "hot") && has(110'000, "hot"), "a minute of game time");
    gauge.receive(events[1], events);
    // 2 every 10 s from game time 10 s: 20 at 110 s and 40 at 210 s of game time.
    require(!has(149'999, "half") && has(150'000, "half"), "ten periods");
    require(!has(249'999, "full") && has(250'000, "full"), "twenty periods");
    require(!has(269'999, "steam") && has(270'000, "steam"), "and 20 s after both");
    require(!has(639'999, "evening") && has(640'000, "evening"), "ten minutes of running");

    // Learning that the pump was switched on earlier is just more catching up.
    const Event earlier{.origin = 3, .sequence = 1, .time = 10'500, .field = Running, .value = 0};
    gauge.receive(earlier, {earlier});
    require(!has(140'499, "half") && has(140'500, "half"), "from the earliest event");
    require(!has(260'499, "steam") && has(260'500, "steam"), "and everything after it");
}

/// Real boards: a station that learns of everything late, or was off, shows the same at once.
void late_boards_catch_up() {
    WalkingField field(
        11, 0.1,
        {{.hardware = "example-root", .class_name = "", .choices = {}, .place = 0},
         {.hardware = "example-button-lamp", .class_name = "pump", .choices = {{"pump", "north"}}, .place = 0},
         {.hardware = "example-button", .class_name = "boiler", .choices = {}, .place = 0},
         {.hardware = "example-board", .class_name = "gauge", .choices = {}, .place = 0},
         {.hardware = "example-board", .class_name = "gauge", .choices = {}, .place = 1}},
        {{.x = 0, .y = 0}, {.x = 100, .y = 0}});
    enum : std::size_t { Root, Pump, Fire, Near, Far };
    field.node(Root).library().put(pump_house_package::package);
    const auto setup = field.node(Root).library().put(encode(field.setup("s", 1, "pump-house")));
    field.sim.set_position(field.nodes[Far], {.x = 1, .y = 0});
    field.act(Root, [=](Node& n, std::uint64_t t) { n.create_session(setup, t); });
    field.pass(20s);
    require(field.node(Far).device().runner() != nullptr, "the game is everywhere");

    // The far gauge is out of reach when the game starts.
    field.sim.set_position(field.nodes[Far], {.x = 100, .y = 0});
    field.act(Root, [](Node& n, std::uint64_t t) { n.start(t); });
    field.pass(5s);
    field.act(Pump, [](Node& n, std::uint64_t t) { n.input("buttonPressed", t); });
    field.act(Fire, [](Node& n, std::uint64_t t) { n.input("buttonPressed", t); });
    field.pass(120s);
    field.act(Root, [](Node& n, std::uint64_t t) { n.pause(t); });
    field.pass(60s);
    field.act(Root, [](Node& n, std::uint64_t t) { n.start(t); });
    field.pass(30s);

    const std::string expected = R"({"half":true,"full":false,"hot":true,"steam":false,"evening":false})";
    const std::string nothing = R"({"half":false,"full":false,"hot":false,"steam":false,"evening":false})";
    require(field.node(Near).render() == expected, "150 s of game time");
    require(field.node(Far).render() == nothing, "the far gauge has heard nothing");

    field.sim.set_position(field.nodes[Far], {.x = 5, .y = 0});
    field.pass(2s);
    require(field.node(Far).render() == expected, "it catches up at once when somebody comes by");

    // Off for a while, alone afterwards: what it knew stays, and time goes on from there.
    field.sim.set_position(field.nodes[Far], {.x = 100, .y = 0});
    field.pass(5s);
    field.restart(Far);
    field.pass(1s);
    require(!field.node(Far).device().clock()._synchronized && field.node(Far).render() == expected,
            "a restart without a clock keeps what time had brought");
    field.pass(80s);
    require(field.node(Far).render() == R"({"half":true,"full":true,"hot":true,"steam":true,"evening":false})",
            "and it ticks on its own");
    require(field.node(Near).render() == field.node(Far).render(), "like everybody else");

    // Ticks are computed, so nothing about them was ever stored or sent.
    require(field.node(Near).device().runner()->_seen.size() == 2, "two presses are all there is");
}

/// A restarted board without a clock must never be ahead of the others.
void an_unknown_clock_is_never_ahead() {
    WalkingField field(12, 0,
                       {{.hardware = "example-root", .class_name = "", .choices = {}, .place = 0},
                        {.hardware = "example-board", .class_name = "gauge", .choices = {}, .place = 0}},
                       {{.x = 0, .y = 0}});
    field.node(0).library().put(pump_house_package::package);
    const auto setup = field.node(0).library().put(encode(field.setup("s", 1, "pump-house")));
    field.act(0, [=](Node& n, std::uint64_t t) { n.create_session(setup, t); });
    field.pass(10s);
    field.act(0, [](Node& n, std::uint64_t t) { n.start(t); });
    field.pass(595s);
    require(field.node(1).render()->find("\"evening\":false") != std::string::npos, "not evening yet");

    field.sim.set_position(field.nodes[1], {.x = 500, .y = 0});

    for (int i = 0; i < 20; ++i) {
        field.restart(1);
        field.pass(200ms);
        require(field.node(1).render()->find("\"evening\":false") != std::string::npos, "still not");
    }

    field.sim.set_position(field.nodes[1], {.x = 1, .y = 0});
    field.pass(8s);
    require(field.node(1).render()->find("\"evening\":true") != std::string::npos, "now it is");
}

} // namespace

int main() {
    exact_moments();
    the_same_for_every_order(Policy::Discard);
    the_same_for_every_order(Policy::Keep);
    nothing_is_taken_back(Policy::Discard);
    nothing_is_taken_back(Policy::Keep);
    late_boards_catch_up();
    an_unknown_clock_is_never_ahead();
    std::cout << "Time tests passed\n";
}
