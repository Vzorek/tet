#include "bricks/tet/gossip.hpp"
#include "bricks/tet/relay.hpp"
#include "support/walking_field.hpp"
#include "beacon/package.hpp"
#include <iostream>
#include <optional>
#include <set>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Envelope;
using bricks::tet::Gossip;
using bricks::tet::Modification;
using bricks::tet::Node;
using bricks::tet::Relay;

/// Devices that all hear each other, without anything else of a board.
struct Crowd {
    struct Device {
        std::set<Envelope::Id> seen;
        std::set<Envelope::Id> dropped; ///< Seen, but not held any more.
        std::mt19937_64 random;
        std::unique_ptr<Gossip> gossip;
        std::uint64_t seq = 1;
        bool has_clock = true;
        std::size_t summaries = 0, lists = 0, events = 0, registers = 0;
    };

    std::vector<std::unique_ptr<Device>> devices;
    std::vector<std::pair<std::size_t, std::vector<std::uint8_t>>> air;
    std::mt19937_64 random{1};
    double loss = 0;
    std::optional<std::size_t> alone; ///< A device out of reach of the others.
    std::uint64_t now = 0;

    explicit Crowd(std::size_t count, std::size_t limit = 255) {
        for (std::size_t i = 0; i < count; ++i) {
            devices.push_back(std::make_unique<Device>());
            auto& device = *devices.back();
            device.random.seed(i);
            device.gossip = std::make_unique<Gossip>(limit, [&device] { return device.random(); });
            device.gossip->send_nearby = [this, i, limit](const std::vector<std::uint8_t>& bytes) {
                require(bytes.size() <= limit, "every packet must fit");
                air.emplace_back(i, bytes);
            };
            device.gossip->send_register = [this, i](std::uint64_t) {
                ++devices[i]->registers;
                std::vector<std::uint8_t> bytes{'R'};
                bricks::tet::detail::put(bytes, devices[i]->seq, 8);
                bricks::tet::detail::put(bytes, devices[i]->has_clock, 1);
                air.emplace_back(i, bytes);
            };
        }
    }

    Gossip::View view(std::size_t i) {
        auto& d = *devices[i];
        return {.seq = d.seq,
                .run = 7,
                .has_clock = d.has_clock,
                .seen = &d.seen,
                .find = [&d](const Envelope::Id& id) -> std::vector<std::uint8_t> {
                    if (!d.seen.contains(id) || d.dropped.contains(id))
                        return {};

                    std::vector<std::uint8_t> out{'T'};
                    bricks::tet::detail::put(out, id.first, 8);
                    bricks::tet::detail::put(out, id.second, 8);
                    return out;
                }};
    }

    void deliver(std::size_t to, const std::vector<std::uint8_t>& bytes) {
        auto& d = *devices[to];

        if (Gossip::handles(bytes[0])) {
            d.gossip->receive(bytes, now, view(to));
            return;
        }

        bricks::tet::detail::Reader in{.bytes = bytes, .offset = 1};

        if (bytes[0] == 'R') {
            const auto seq = in.get(8);
            const bool with_time = in.get(1) != 0;

            if (seq >= d.seq)
                d.gossip->heard_register(with_time);

            d.has_clock |= with_time;

            if (seq > d.seq) {
                d.seq = seq;
                d.gossip->changed();
            }

            return;
        }

        const auto origin = in.get(8);
        const Envelope::Id id{origin, in.get(8)};

        if (d.seen.insert(id).second)
            d.gossip->changed();

        d.gossip->heard(id);
    }

    void pass(std::uint64_t duration) {
        for (const auto end = now + duration; now < end;) {
            now += 20;

            for (std::size_t i = 0; i < devices.size(); ++i)
                devices[i]->gossip->poll(now, view(i));

            const auto packets = std::move(air);
            air.clear();

            for (const auto& [from, bytes] : packets) {
                auto& d = *devices[from];
                d.summaries += bytes[0] == Gossip::summary_magic;
                d.lists += bytes[0] == Gossip::list_magic;
                d.events += bytes[0] == 'T';

                for (std::size_t to = 0; to < devices.size(); ++to) {
                    if (alone && (to == *alone || from == *alone))
                        continue;

                    if (to != from && std::uniform_real_distribution<>(0, 1)(random) >= loss)
                        deliver(to, bytes);
                }
            }
        }
    }

    template <typename Get> std::size_t total(Get get) {
        std::size_t out = 0;

        for (const auto& device : devices)
            out += get(*device);

        return out;
    }

    bool agree() {
        return std::ranges::all_of(
            devices, [&](const auto& d) { return d->seen == devices[0]->seen && d->seq == devices[0]->seq; });
    }
};

/// Every device holds a random part of all events, with gaps.
void fill(Crowd& crowd, std::size_t origins, std::uint64_t length, double share) {
    for (std::size_t origin = 1; origin <= origins; ++origin) {
        for (std::uint64_t sequence = 1; sequence <= length; ++sequence) {
            const Envelope::Id id{origin, sequence};
            bool held = false;

            for (auto& device : crowd.devices) {
                if (std::uniform_real_distribution<>(0, 1)(crowd.random) < share) {
                    device->seen.insert(id);
                    held = true;
                }
            }

            if (!held)
                crowd.devices[0]->seen.insert(id);
        }
    }
}

void differences_are_found_and_sent(std::size_t limit, double loss) {
    for (const std::size_t count : {2, 5, 12}) {
        Crowd crowd(count, limit);
        crowd.loss = loss;
        fill(crowd, 30, 20, 0.5);
        crowd.pass(loss > 0 ? 60'000 : 20'000);
        require(crowd.agree() && crowd.devices[0]->seen.size() == 600, "everyone ends up with everything");
    }
}

void long_histories_with_gaps() {
    Crowd crowd(2);
    fill(crowd, 2, 500, 0.5);
    crowd.pass(30'000);
    require(crowd.agree() && crowd.devices[0]->seen.size() == 1000,
            "gaps further than a list describes are filled too");
}

void only_what_is_missing_is_sent() {
    Crowd crowd(6);
    fill(crowd, 10, 20, 1.0);
    const Envelope::Id fresh{3, 21};
    crowd.devices[0]->seen.insert(fresh);
    crowd.devices[0]->gossip->changed();
    crowd.pass(3000);
    require(crowd.agree(), "the new event spreads");
    require(crowd.total([](auto& d) { return d.events; }) <= 3, "and nothing else is sent");
}

void holders_share_the_work() {
    Crowd crowd(8);
    fill(crowd, 10, 10, 1.0);
    crowd.devices[7]->seen.clear();
    crowd.pass(10'000);
    require(crowd.agree(), "a newcomer gets everything");
    require(crowd.total([](auto& d) { return d.events; }) < 200, "100 events from seven holders, mostly sent once");
    const auto lists = crowd.total([](auto& d) { return d.lists; });
    require(lists < 9, "holders do not all list what they have");
}

void an_agreeing_crowd_is_quiet() {
    for (const std::size_t count : {2, 10, 40}) {
        Crowd crowd(count);
        fill(crowd, 10, 10, 1.0);
        crowd.pass(10'000);
        const auto before = crowd.total([](auto& d) { return d.summaries + d.lists + d.events + d.registers; });
        crowd.pass(10'000);
        const auto sent = crowd.total([](auto& d) { return d.summaries + d.lists + d.events + d.registers; }) - before;
        require(sent >= 3 && sent <= 60, "traffic must not grow with the crowd");
    }
}

void a_lonely_device_says_hello_often() {
    Crowd crowd(1);
    crowd.pass(20'000);
    const auto before = crowd.devices[0]->summaries;
    crowd.pass(10'000);
    const auto hellos = crowd.devices[0]->summaries - before;
    require(hellos >= 35 && hellos <= 60, "four times a second");

    // With a neighbour around it is as quiet as any other.
    Crowd pair(2);
    pair.pass(20'000);
    const auto sent = pair.total([](auto& d) { return d.summaries; });
    pair.pass(10'000);
    require(pair.total([](auto& d) { return d.summaries; }) - sent <= 15, "company makes it quiet");
}

/// A device that was alone meets others; returns how long it takes until it knows the register and the time.
std::uint64_t introduction(std::size_t others, bool has_seq, double loss) {
    Crowd crowd(others + 1);
    crowd.loss = 1;
    crowd.devices[0]->has_clock = false;

    for (std::size_t i = 1; i <= others; ++i)
        crowd.devices[i]->seq = 9;

    if (has_seq)
        crowd.devices[0]->seq = 9;

    // The others hear each other but not device 0.
    crowd.alone = 0;
    crowd.loss = loss;
    crowd.pass(30'000);
    crowd.alone.reset();
    const auto met = crowd.now;

    while (crowd.devices[0]->seq != 9 || !crowd.devices[0]->has_clock) {
        require(crowd.now - met < 5000, "an introduction must not take long");
        crowd.pass(20);
    }

    return crowd.now - met;
}

void a_newcomer_is_introduced_at_once() {
    std::uint64_t worst = 0;

    for (const std::size_t others : {1, 2, 10, 25}) {
        for (const bool has_seq : {false, true})
            worst = std::max(worst, introduction(others, has_seq, 0));
    }

    require(worst <= 500, "register and time within half a second of contact");
    std::cout << "introduction within " << worst << " ms, with loss " << introduction(10, false, 0.3) << " ms\n";

    // A device that loses its clock among others is heard as well.
    for (std::size_t i = 0; i < 10; ++i) {
        Crowd settled(26);
        settled.pass(20'000);
        settled.devices[i]->has_clock = false;
        settled.pass(3000);
        require(settled.devices[i]->has_clock, "a device without a clock is never silenced");
    }

    // And not by everybody at once.
    Crowd crowd(26);
    crowd.alone = 0;
    crowd.pass(30'000);

    for (std::size_t i = 1; i < 26; ++i)
        crowd.devices[i]->seq = 9;

    crowd.devices[0]->has_clock = false;
    crowd.alone.reset();
    crowd.pass(2000);
    require(crowd.devices[0]->seq == 9 && crowd.devices[0]->has_clock, "the newcomer is introduced");
    require(crowd.total([](auto& d) { return d.registers; }) <= 8, "by a few of its neighbours");
}

void a_passer_by_is_noticed() {
    Crowd crowd(6);
    fill(crowd, 10, 10, 1.0);
    crowd.devices[5]->seen.erase({4, 9});
    crowd.pass(10'000);
    require(crowd.agree(), "everyone agrees");

    // Device 0 left, learned something elsewhere and comes by for a few seconds.
    crowd.devices[0]->seen.insert({9, 11});
    crowd.devices[0]->gossip->changed();
    crowd.pass(1000);
    require(crowd.devices[3]->seen.contains({9, 11}), "news are passed on within a second");

    // The same without any sign: both timers are slow.
    crowd.devices[0]->seen.insert({9, 12});
    crowd.pass(4000);
    require(crowd.devices[3]->seen.contains({9, 12}), "and within a few seconds even from a settled device");
}

void older_registers_are_answered() {
    Crowd crowd(5);
    crowd.pass(5000);
    crowd.devices[2]->seq = 9;
    crowd.devices[2]->gossip->changed();
    crowd.pass(2000);
    require(crowd.agree() && crowd.devices[0]->seq == 9, "the newest register spreads");
    require(crowd.total([](auto& d) { return d.registers; }) < 12, "without everyone repeating it");
}

void lost_events_do_not_keep_the_air_busy() {
    Crowd crowd(3);
    fill(crowd, 5, 10, 1.0);

    // Device 0 knows of an event that nobody holds any more.
    crowd.devices[0]->seen.insert({2, 11});
    crowd.devices[0]->dropped.insert({2, 11});
    crowd.pass(30'000);
    const auto before = crowd.total([](auto& d) { return d.lists; });
    crowd.pass(20'000);
    require(crowd.total([](auto& d) { return d.lists; }) - before < 40, "devices stop asking for what nobody has");

    crowd.devices[1]->seen.insert({3, 11});
    crowd.devices[1]->gossip->changed();
    crowd.pass(6000);
    require(crowd.devices[2]->seen.contains({3, 11}), "and new events still spread");
}

void malformed_packets_are_ignored() {
    Crowd crowd(2);
    fill(crowd, 5, 10, 1.0);
    const auto before = crowd.devices[0]->seen;

    for (int i = 0; i < 50'000; ++i) {
        std::vector<std::uint8_t> bytes(crowd.random() % 90);

        for (auto& byte : bytes)
            byte = static_cast<std::uint8_t>(crowd.random());

        if (bytes.size() > 2) {
            bytes[0] = i % 2 == 0 ? Gossip::summary_magic : Gossip::list_magic;
            bytes[1] = 1;
        }

        crowd.devices[0]->gossip->receive(bytes, crowd.now, crowd.view(0));
    }

    crowd.pass(5000);
    require(crowd.devices[0]->seen == before, "noise changes nothing");
}

Envelope event(std::uint64_t origin, std::uint64_t sequence) {
    return {.kind = Envelope::Kind::Modifications,
            .run = 5,
            .definition = 6,
            .origin = origin,
            .sequence = sequence,
            .schema = 7,
            .modifications = {{.field = 0, .kind = Modification::Kind::Raise, .value = 1, .writer = 0}},
            .seen = {},
            .time = 8};
}

void a_relay_is_a_circular_buffer() {
    esp_partition_t flash{4 * 4096};
    auto log =
        std::make_unique<bricks::chronicler::Chronicler>(bricks::chronicler::Chronicler::create(&flash, 1, false));
    auto relay = std::make_unique<Relay>(*log, 5, 6);
    constexpr std::uint64_t count = 2000;

    for (std::uint64_t i = 1; i <= count; ++i) {
        require(relay->receive(encode(event(1, i))), "a new event is stored");
        require(!relay->receive(encode(event(1, i))), "once");
        require(relay->find({1, i}) == encode(event(1, i)), "and can be passed on");
    }

    require(relay->size() < count && relay->find({1, 1}).empty(), "the oldest events are dropped");
    require(!relay->receive(encode(event(1, 1))), "but not taken again");

    for (std::uint64_t i = count - relay->size() + 1; i <= count; ++i)
        require(relay->find({1, i}) == encode(event(1, i)), "all held events are intact after wrapping");

    const auto held = relay->size();
    relay.reset();
    log.reset();
    log = std::make_unique<bricks::chronicler::Chronicler>(
        bricks::chronicler::Chronicler::load_or_create(&flash, 1, false));
    relay = std::make_unique<Relay>(*log, 5, 6);
    require(relay->size() == held && relay->find({1, count}) == encode(event(1, count)), "a restart keeps them");

    auto wrong = event(2, 1);
    wrong.run = 4;
    require(!relay->receive(encode(wrong)), "another run");
    wrong = event(2, 1);
    wrong.definition = 4;
    require(!relay->receive(encode(wrong)), "another game");
    wrong = event(2, 1);
    wrong.kind = Envelope::Kind::Checkpoint;
    wrong.times.assign(1, 0);
    require(!relay->receive(encode(wrong)), "a checkpoint");
    require(!relay->receive(std::vector<std::uint8_t>{'T', 2}), "noise");
}

/// Two stations that never meet, and a board without a part that walks between them.
void a_transceiver_links_stations(bool restarts) {
    WalkingField field(
        9, 0.2,
        {{.hardware = "example-root", .class_name = "", .choices = {}, .place = 0},
         {.hardware = "example-button-lamp", .class_name = "beacon", .choices = {}, .place = 0},
         {.hardware = "example-button-lamp", .class_name = "beacon", .choices = {}, .place = 1},
         {.hardware = "example-transceiver", .class_name = "", .choices = {}, .place = 0, .carried = true}},
        {{.x = 0, .y = 0}, {.x = 100, .y = 0}});
    constexpr std::size_t carrier = 3;
    field.choose = [](std::size_t) { return std::vector<double>{1, 1}; };
    field.node(0).library().put(beacon_package::package);
    const auto setup = field.node(0).library().put(encode(field.setup("s", 1, "beacon")));
    field.act(0, [=](Node& n, std::uint64_t t) { n.create_session(setup, t); });
    field.walk(30min);

    for (int i = 0; i < 120 && !field.node(2).device().runner(); ++i)
        field.pass(5s);

    require(field.node(2).device().runner() != nullptr, "the transceiver carries the game");
    require(field.node(carrier).problem() == "unassigned" && field.node(carrier).device().relay() != nullptr &&
                !field.node(carrier).render(),
            "and plays no part itself");

    field.act(0, [](Node& n, std::uint64_t t) { n.start(t); });

    for (int i = 0; i < 60 && !field.node(2).device().state().timeline.running(); ++i)
        field.pass(5s);

    field.act(2, [](Node& n, std::uint64_t t) { require(n.input("buttonPressed", t), "the far station plays"); });

    for (int i = 0; i < 60 && field.node(1).render() != R"({"lampOn":true})"; ++i) {
        field.pass(5s);

        if (restarts)
            field.restart(carrier);
    }

    require(field.node(1).render() == R"({"lampOn":true})", "the transceiver carries events");
    require(field.node(0).device().relay() != nullptr && field.node(0).device().relay()->size() == 1,
            "a root without a part stores them as well");
}

} // namespace

int main() {
    differences_are_found_and_sent(255, 0);
    differences_are_found_and_sent(255, 0.3);
    differences_are_found_and_sent(64, 0);
    long_histories_with_gaps();
    only_what_is_missing_is_sent();
    holders_share_the_work();
    an_agreeing_crowd_is_quiet();
    a_lonely_device_says_hello_often();
    a_newcomer_is_introduced_at_once();
    a_passer_by_is_noticed();
    older_registers_are_answered();
    lost_events_do_not_keep_the_air_busy();
    malformed_packets_are_ignored();
    a_relay_is_a_circular_buffer();
    a_transceiver_links_stations(false);
    a_transceiver_links_stations(true);
    std::cout << "Gossip tests passed\n";
}
