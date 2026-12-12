// Shared values: the root's order of writes, and a device's held writes on top of the root's answer.
#include "bricks/tet/shared/gossip.hpp"
#include "bricks/tet/shared/held.hpp"
#include "bricks/tet/shared/order.hpp"

#include <chrono>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace bricks::tet;
using shared::Held;
using shared::Kind;
using shared::Operation;
using shared::Order;
using shared::Part;
using shared::Slot;
using shared::Write;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ":" << where.line() << ": " << message << "\n";
    std::exit(1);
}

constexpr DeviceId west = 0xaa0000000002, east = 0xaa0000000003;

constexpr std::uint32_t at(std::uint32_t minute, std::uint32_t second = 0) {
    return (60 * minute + second) * 1000;
}

const std::array bar{Slot{.kind = Kind::Bounded, .initial = 800, .low = 0, .high = 1000}};

/// One of every kind.
const std::array every_kind{
    Slot{.kind = Kind::Sum, .initial = 10},
    Slot{.kind = Kind::Max, .initial = 5, .high = 100},
    Slot{.kind = Kind::Min, .initial = 50},
    Slot{.kind = Kind::Flag, .low = 0, .high = 1},
    Slot{.kind = Kind::Latest},
    Slot{.kind = Kind::Bounded, .initial = 20, .low = 0, .high = 30},
};

Write write(DeviceId device, std::uint16_t number, std::uint32_t when, std::int32_t amount, std::uint8_t slot = 0,
            Operation operation = Operation::Add) {
    return {.device = device, .number = number, .when = when, .parts = {{operation, slot, amount}}};
}

/// The root hears a write as it happens.
bool tell(Order& order, const Write& made) {
    return order.count(made, made.when);
}

/// The organizer's change, at session clock `when`.
bool organize(Order& order, std::uint32_t when, std::vector<Part> parts) {
    const auto number = static_cast<std::uint16_t>(order.counted(shared::organizer) + 1);
    return order.count({.device = shared::organizer, .number = number, .when = when, .event = 0, .parts = std::move(parts)},
                       when);
}

std::size_t places(const Held& held) {
    return held.writes() + held.combined();
}

std::int32_t value(Order& order, std::size_t slot = 0) {
    return order.values()[slot].value;
}

void every_kind_changes_its_way() {
    Order order(every_kind);
    Held held(every_kind);
    std::uint16_t number = 0;

    // Each kind's amounts, and the value after each.
    const std::array<std::array<std::int32_t, 3>, 6> amounts{
        {{5, -20, 7}, {9, 7, 1000}, {40, 60, -3}, {1, 1, 1}, {8, -2, 3}, {15, -100, 4}}};
    const std::array<std::array<std::int32_t, 3>, 6> expected{
        {{15, -5, 2}, {9, 9, 100}, {40, 40, -3}, {1, 1, 1}, {8, -2, 3}, {30, 0, 4}}};

    for (std::uint8_t slot = 0; slot < every_kind.size(); ++slot) {
        require(held.shown(slot) == every_kind[slot].initial && value(order, slot) == every_kind[slot].initial,
                "a value starts at its initial one");

        for (std::size_t i = 0; i < 3; ++i) {
            ++number;
            const auto made = write(west, number, at(number), amounts[slot][i], slot, operation(every_kind[slot].kind));
            require(tell(order, made) && held.hold(made), "a new write is taken");
            require(value(order, slot) == expected[slot][i], "the root's value");
            require(held.shown(slot) == expected[slot][i], "a device shows it at once");
        }
    }
}

void sums_do_not_wrap() {
    constexpr auto most = std::numeric_limits<std::int32_t>::max();
    Order order(every_kind);
    tell(order, write(west, 1, 1, most));
    tell(order, write(west, 2, 2, most));
    require(value(order) == most, "a sum stops at its range's end");
}

void write_bytes() {
    const Write made{.device = west,
                     .number = 513,
                     .when = 0xfedcba98,
                     .event = 7,
                     .parts = {{Operation::Add, 3, -100}, {Operation::Set, 255, 1 << 30}, {Operation::Lower, 1, 4}}};
    std::array<std::uint8_t, 64> buffer{};
    bayou::detail::PacketWriter out(buffer);
    require(made.encode(out), "a write fits");

    const auto bytes = *out.written();
    require(bytes.size() == Write::fixed_bytes + 3 * Write::part_bytes, "a write's size");
    require(Write::decode(bytes) == made, "a write comes back as it was");

    for (std::size_t size = 0; size < bytes.size(); ++size) {
        const auto cut = Write::decode(bytes.first(size));
        require(!cut || cut->parts.size() < 3, "a cut write is refused or shorter");
        require(cut.has_value() == (size == Write::fixed_bytes + 6 || size == Write::fixed_bytes + 12),
                "a write ends with a part");
    }

    buffer[Write::fixed_bytes] = 5;
    require(!Write::decode(bytes), "an unknown operation is refused");

    bayou::detail::PacketWriter small(std::span{buffer}.first(20));
    require(!made.encode(small), "a write that does not fit is not written");

    // What encodes decodes: a write of more parts than one may hold is refused when written, not when read.
    std::array<std::uint8_t, 256> room{};
    Write most{.device = west, .number = 1, .when = 1, .event = 1, .parts = {}};

    for (std::size_t i = 0; i < Write::max_parts; ++i)
        most.parts.push_back({Operation::Add, static_cast<std::uint8_t>(i), 1});

    bayou::detail::PacketWriter whole(room);
    require(most.encode(whole) && Write::decode(*whole.written()) == most, "the most parts a write holds");
    most.parts.push_back({Operation::Add, 0, 1});
    bayou::detail::PacketWriter over(room);
    require(!most.encode(over), "one more is not written");
    require(Write::max_game_parts + shared::Devices::max_bytes <= Write::max_parts,
            "a callback's values of the game and its device's own values fit one write");
}

void late_write_takes_its_place() {
    Order order(bar);
    require(tell(order, write(east, 1, at(5), 300)) && value(order) == 1000, "a heal past full is wasted");
    require(tell(order, write(east, 2, at(30), -50)) && value(order) == 950, "a hit counts");

    // Heard last, but the bar was never full after all.
    require(tell(order, write(west, 1, at(1), -200)), "a late hit counts");
    require(value(order) == 850, "a late hit counts when it happened");

    // Before any write so far, and one in the middle of a minute that has another.
    require(tell(order, write(west, 2, at(5, 30), -100)) && value(order) == 750, "between others");
    Order other(bar);
    tell(other, write(west, 1, at(5, 10), 300));
    tell(other, write(east, 1, at(5, 5), -800));
    require(value(other) == 300, "in the same minute");
}

void same_time_goes_by_device() {
    for (const bool west_first : {true, false}) {
        Order order(every_kind);
        const auto a = write(west, 1, 1000, 1, 4, Operation::Set);
        const auto b = write(east, 1, 1000, 2, 4, Operation::Set);
        tell(order, west_first ? a : b);
        tell(order, west_first ? b : a);
        require(value(order, 4) == 2, "the higher id is later");

        Held held(every_kind);
        held.hold(west_first ? a : b);
        held.hold(west_first ? b : a);
        require(held.shown(4) == 2, "on a device too");
    }
}

void counted_once() {
    Order order(bar);
    Held held(bar);
    const auto hit = write(west, 1, 1000, -100);

    for (const bool first : {true, false, false}) {
        require(tell(order, hit) == first && held.hold(hit) == first, "only the first is taken");
        require(value(order) == 700 && held.shown(0) == 700, "a write from another carrier changes nothing");
    }

    const auto third = write(west, 3, 3000, -100);
    require(!tell(order, third) && !held.hold(third), "a write after a gap waits");
    require(order.counted(west) == 1 && held.heard(west) == 1, "and is not counted");
}

void counted_writes_are_forgotten() {
    Order order(bar);
    Held held(bar);

    for (std::uint16_t number = 1; number <= 4; ++number)
        held.hold(write(west, number, at(number), -100));

    held.hold(write(east, 1, at(9), -10));
    require(held.shown(0) == 390 && places(held) == 5, "all shown");

    tell(order, *held.write(west, 1));
    tell(order, *held.write(west, 2));
    const auto early = order.confirm();
    tell(order, *held.write(west, 3));
    held.confirm(order.confirm());
    require(places(held) == 2 && !held.write(west, 3) && held.write(west, 4), "what is counted is forgotten");
    require(held.shown(0) == 390, "and counts once");

    held.confirm(early);
    require(held.shown(0) == 390, "an older answer changes nothing");
    require(!held.hold(write(west, 2, at(2), -100)) && held.shown(0) == 390, "nor does a write counted before");

    // The root may have counted writes this device never heard.
    for (std::uint16_t number = 4; number <= 6; ++number)
        tell(order, write(west, number, at(number), -100));

    held.confirm(order.confirm());
    require(held.shown(0) == 190 && held.heard(west) == 6 && places(held) == 1, "an answer stands for unheard writes");
}

/// The doc's worked example, docs/full-root.md.
void two_groups() {
    Order order(bar);
    Held at_west(bar), at_east(bar);
    std::vector<Write> hits, heals;

    for (std::uint16_t number = 1; number <= 3; ++number)
        hits.push_back(write(west, number, at(number), -100));

    heals.push_back(write(east, 1, at(1, 30), 100));

    for (std::uint16_t number = 2; number <= 4; ++number)
        heals.push_back(write(east, number, at(number + 2), 100));

    for (const auto& hit : hits)
        at_west.hold(hit);

    for (const auto& heal : heals)
        at_east.hold(heal);

    require(at_west.shown(0) == 500 && at_east.shown(0) == 1000, "step 1");

    for (const auto& heal : heals)
        tell(order, heal);

    auto answer = order.confirm();
    at_east.confirm(answer);
    require(value(order) == 1000 && places(at_east) == 0, "step 2");

    at_west.confirm(answer);

    for (const auto& hit : hits)
        at_east.hold(hit);

    require(at_west.shown(0) == 700 && at_east.shown(0) == 700, "step 3");

    for (std::uint16_t number = 1; number <= 3; ++number)
        tell(order, *at_east.write(west, number));

    answer = order.confirm();
    at_east.confirm(answer);
    require(value(order) == 900 && at_east.shown(0) == 900 && at_west.shown(0) == 700, "step 4");

    at_west.confirm(answer);
    require(at_west.shown(0) == 900 && places(at_west) == 0, "step 5");
    require(!at_west.hold(hits[0]) && !tell(order, hits[0]), "step 6");
}

void clamped_in_order() {
    const std::array health{Slot{.kind = Kind::Bounded, .initial = 50, .low = 0, .high = 100}};
    const auto play = [&](std::initializer_list<std::int32_t> amounts) {
        Order order(health);
        Held held(health);
        std::uint16_t number = 0;

        for (const auto amount : amounts) {
            ++number;
            tell(order, write(west, number, at(number), amount));
            held.hold(write(west, number, at(number), amount));
        }

        require(value(order) == held.shown(0), "a device clamps as the root does");
        return value(order);
    };

    require(play({-80, 30}) == 30, "at the bottom");
    require(play({30, -80}) == 0, "in order");
    require(play({80, -30}) == 70, "at the top");
    require(play({80, -300, 300, -1}) == 99, "at both");
}

void organizer_sets() {
    Order order(bar);
    Held held(bar);
    const auto late = write(west, 1, at(2), -500);
    const auto after = write(east, 1, at(4), -50);
    held.hold(late);
    held.hold(after);

    organize(order, at(3), {{Operation::Set, 0, 600}});
    held.confirm(order.confirm());
    require(held.shown(0) == 550, "a device ignores what it holds from before the set");

    tell(order, late);
    require(value(order) == 600, "a set overrides what happened before it, heard later");

    tell(order, after);
    require(value(order) == 550, "what happened after applies on top");

    tell(order, write(east, 2, at(3), -50));
    require(value(order) == 550, "the set is last at its moment");

    organize(order, at(5), {{Operation::Add, 0, 25}});
    held.confirm(order.confirm());
    require(value(order) == 575 && held.shown(0) == 575 && places(held) == 0, "the organizer may add too");

    organize(order, at(6), {{Operation::Set, 0, 5000}});
    require(value(order) == 1000, "within the value's bounds");
}

/// The writes of `device` from the root's counter on that `held` can hand over to it.
unsigned hand_over(const Held& held, Order& order, DeviceId device) {
    unsigned out = 0;

    while (const auto made = held.write(device, static_cast<std::uint16_t>(order.counted(device) + 1))) {
        require(tell(order, *made), "what is handed over counts");
        ++out;
    }

    return out;
}

/// Whatever comes past the cap, all that was held whole can be handed over.
void hands_over_past_the_cap() {
    constexpr unsigned devices = 50;

    for (const unsigned extra : {0u, 1u, 10u, 100u, 2000u}) {
        Order order(every_kind);
        Held held(every_kind);

        for (unsigned i = 0; i < Held::cap + extra; ++i) {
            // Two changes take a write's one place.
            auto made = write(1 + i % devices, static_cast<std::uint16_t>(1 + i / devices), 1000 + i, 1);
            made.parts.push_back({Operation::Add, 5, -1});
            require(held.hold(made), "there is room");
        }

        require(held.writes() == Held::cap && (held.combined() > 0) == (extra > 0), "512 writes are held whole");
        require(held.shown(0) == static_cast<int>(10 + Held::cap + extra), "and all show");
        unsigned handed = 0;

        for (DeviceId device = 1; device <= devices; ++device)
            handed += hand_over(held, order, device);

        require(handed == Held::cap, "the root can count each of them");
    }
}

void half_counted() {
    const std::array slots{Slot{.kind = Kind::Sum}, Slot{.kind = Kind::Bounded, .low = 0, .high = 10}};
    Order order(slots);
    Held held(slots);
    std::vector<Write> writes;

    // Ann's first 80 whole, East's, then Ann's 81 to 100 combined.
    for (std::uint16_t number = 1; number <= 100; ++number) {
        if (number == 81) {
            for (std::uint16_t other = 1; other <= Held::cap - 80; ++other)
                held.hold(write(east, other, 1000u * other, 1));
        }

        writes.push_back(write(west, number, 1000u * number, number % 2 ? 3 : -2, number % 4 == 0));
        held.hold(writes.back());
    }

    Order all(slots);

    for (const auto& made : writes)
        tell(all, made);

    for (std::uint16_t other = 1; other <= Held::cap - 80; ++other)
        tell(all, write(east, other, 1000u * other, 1));

    const auto shows_all = [&] { return held.shown(0) == value(all) && held.shown(1) == value(all, 1); };
    require(held.write(west, 80) && !held.write(west, 81) && held.heard(west) == 100 && shows_all(), "81 on combined");

    const auto count_to = [&](std::uint16_t number) {
        while (order.counted(west) < number)
            tell(order, writes[order.counted(west)]);

        held.confirm(order.confirm());
    };

    count_to(10);
    require(!held.write(west, 10) && held.write(west, 11) && held.write(west, 80) && held.heard(west) == 100,
            "what is held whole is not thrown away");
    require(shows_all(), "nor hidden");

    held.hold(write(east, Held::cap - 79, 600'000, 1));
    tell(all, write(east, Held::cap - 79, 600'000, 1));
    require(held.write(east, Held::cap - 79).has_value(), "there is room again");
    held.hold(write(west, 101, 101'000, 1));
    tell(all, write(west, 101, 101'000, 1));
    require(!held.write(west, 101) && held.heard(west) == 101 && shows_all(), "after combined ones, all are");

    count_to(80);
    require(held.heard(west) == 101 && held.combined() > 0 && shows_all(), "nothing combined is counted yet");

    count_to(90);
    require(held.heard(west) == 90 && held.combined() == 0, "half counted: the rest is wanted again");
    tell(order, write(east, 1, 1000, 1)); // So that the two sums below differ only by the rest.
    held.confirm(order.confirm());
    require(held.shown(1) == value(order, 1), "and nothing counts twice");

    for (const auto& made : writes)
        held.hold(made);

    held.hold(write(west, 101, 101'000, 1));
    require(held.write(west, 91) && held.heard(west) == 101 && shows_all(), "heard again, all shows");
}

/// Values go on updating when no new pair of device and value fits.
void full_of_pairs() {
    const std::vector<Slot> slots(6, Slot{.kind = Kind::Sum});
    Held held(slots);
    std::map<DeviceId, std::uint16_t> numbers;
    int taken = 0;

    for (unsigned i = 0; i < Held::cap + 3000; ++i) {
        const DeviceId device = 1 + i % 100;

        if (held.hold(write(device, ++numbers[device], 1000 + i, 1, (i / 100) % 6)))
            ++taken;
        else
            --numbers[device];
    }

    require(held.combined() == Held::combined_cap, "full");
    require(held.hold(write(1, ++numbers[1], 99'999, 1)), "a pair that has an entry takes more");
    int shown = 0;

    for (std::uint8_t slot = 0; slot < 6; ++slot)
        shown += held.shown(slot);

    require(shown == taken + 1, "what was taken shows");
}

void combined_latest_is_the_newest() {
    const std::array slots{Slot{.kind = Kind::Latest}, Slot{.kind = Kind::Sum}};
    Held held(slots);

    for (std::uint16_t number = 1; number <= Held::cap; ++number)
        held.hold(write(east, number, at(1) + number, 1, 1));

    // Combined: a later one, then two of another device that happened before it.
    held.hold(write(east, Held::cap + 1, at(9), 999, 0, Operation::Set));
    held.hold(write(west, 1, at(7), 111, 0, Operation::Set));
    require(held.shown(0) == 999, "the newest shows");

    held.hold(write(west, 2, at(8), 222, 0, Operation::Set));
    require(held.combined() == 2 && held.shown(0) == 999, "still");

    held.hold(write(west, 3, at(10), 333, 0, Operation::Set));
    require(held.combined() == 2 && held.shown(0) == 333, "until another is");
}

/// An organizer's set applies to a combined entry whole, by its newest write.
void set_and_combined() {
    const std::array slots{Slot{.kind = Kind::Sum}};
    Order order(slots);
    Held held(slots);

    for (std::uint16_t number = 1; number <= Held::cap + 10; ++number)
        held.hold(write(west, number, at(1) + number, 1));

    organize(order, at(1) + Held::cap + 5, {{Operation::Set, 0, 50}});
    held.confirm(order.confirm());
    require(held.shown(0) == 60, "its newest is after the set");

    organize(order, at(1) + Held::cap + 10, {{Operation::Set, 0, 50}});
    held.confirm(order.confirm());
    require(held.shown(0) == 50, "its newest is not");
}

void root_restarts() {
    Order order(bar);
    Held held(bar);

    for (std::uint16_t number = 1; number <= 50; ++number) {
        tell(order, write(west, number, number, -1));
        held.confirm(order.confirm());
    }

    require(order.confirm().number == order.confirm().number, "an answer that counts nothing new has no new number");

    Order restarted(bar);

    for (std::uint16_t number = 1; number <= 50; ++number)
        tell(restarted, write(west, number, number, -1));

    require(restarted.confirm().number == order.confirm().number, "a journal gives the same answers");
    held.hold(write(west, 51, 51, -1));
    tell(restarted, write(west, 51, 51, -1));
    held.confirm(restarted.confirm());
    require(held.writes() == 0 && held.shown(0) == 749, "a device takes the restarted root's next answer");
}

void answer_since() {
    Order order(bar);
    Held held(bar);
    held.hold(write(west, 1, 1, -100));
    tell(order, write(west, 1, 1, -100));
    const auto first = order.confirm();
    tell(order, write(east, 1, 2, -50));
    auto second = order.confirm();
    second.since = first.number;
    std::erase_if(second.counters, [](const auto& counter) { return counter.device == west; });

    held.confirm(second);
    require(held.shown(0) == 700 && held.writes() == 1, "an answer from after the device's own is not taken");
    held.confirm(first);
    held.confirm(second);
    require(held.shown(0) == 650 && held.writes() == 0, "one that reaches back is");
}

void wrong_clock() {
    Order order(bar);
    require(order.count(write(west, 1, 4'000'000'000u, -500), at(1)) && value(order) == 300, "a future write counts");
    organize(order, at(2), {{Operation::Set, 0, 600}});
    require(value(order) == 600, "when it was heard, so a set after it stands");
    require(order.count(write(east, 1, at(0, 30), -50), at(3)) && value(order) == 600, "a past one when it happened");
}

void same_moment_as_a_set() {
    Order order(every_kind);
    Held held(every_kind);
    const auto first = write(west, 1, 1000, 1, 4, Operation::Set);
    const auto second = write(west, 2, 1000, 2, 4, Operation::Set);
    tell(order, first);
    held.confirm(order.confirm());
    held.hold(second);
    require(held.shown(4) == 2, "a device's second set in a millisecond shows");

    organize(order, 1000, {{Operation::Set, 4, 3}});
    held.confirm(order.confirm());
    tell(order, second);
    require(held.shown(4) == 3 && value(order, 4) == 3, "but the organizer's is the last");
}

void too_many() {
    Order order(bar);

    for (DeviceId device = 1; device <= 300; ++device)
        require(!tell(order, write(device, 2, 1, 1)), "a gap");

    require(tell(order, write(900, 1, 1, 1)), "a refused write takes no place");

    for (DeviceId device = 1; device <= 300; ++device)
        tell(order, write(device, 1, 1, -1));

    require(organize(order, 5, {{Operation::Set, 0, 5}}) && value(order) == 5, "there is always one for the organizer");

    for (unsigned i = 1; i < 65'535; ++i)
        require(organize(order, 5, {{Operation::Add, 0, 0}}), "the organizer's changes");

    require(!organize(order, 5, {{Operation::Add, 0, 0}}), "too many are reported");
}

/// Any two effects, one after the other, are exactly the one they make together.
void effects_combine_exactly() {
    constexpr auto least = std::numeric_limits<std::int32_t>::min(), most = std::numeric_limits<std::int32_t>::max();
    const std::array amounts{least, -7, -1, 0, 1, 7, most};
    const std::array operations{Operation::Add, Operation::Raise, Operation::Lower, Operation::Set};

    for (const Slot& slot : {Slot{}, Slot{.low = -5, .high = 5}, Slot{.low = 0, .high = most}}) {
        std::vector<shared::Effect> effects;

        for (const auto operation : operations) {
            for (const auto amount : amounts)
                effects.push_back(shared::Effect::of(slot, operation, amount));
        }

        for (const auto& a : effects) {
            for (const auto& b : effects) {
                for (const auto& c : effects) {
                    for (const auto start : amounts) {
                        const auto from = std::clamp(start, slot.low, slot.high);
                        require(a.then(b).then(c).apply(from) == c.apply(b.apply(a.apply(from))), "exactly");
                    }
                }
            }
        }
    }
}

/// A bar's writes combined in full and then counted in full, with a few more on top.
void combined_bar_keeps_its_clamps() {
    const std::array slots{Slot{.kind = Kind::Bounded, .initial = 5, .low = 0, .high = 10}};
    Order order(slots);
    Held held(slots);
    std::mt19937 random(7);

    for (std::uint16_t number = 1; number <= 2000; ++number) {
        // The second half changes nothing, so that what shows is what was combined.
        const auto amount = number <= 1000 ? static_cast<int>(random() % 15) - 7 : 0;
        const auto made = write(west, number, 1000u * number, amount);
        tell(order, made);
        require(held.hold(made) && held.shown(0) == value(order), "a session of hits and heals combines exactly");
    }

    held.confirm(order.confirm());
    require(places(held) == 0 && held.shown(0) == value(order), "counted");
}

/// What the doc says a change does.
void change(const Slot& slot, std::int64_t& now, const Part& part) {
    switch (part.operation) {
    case Operation::Add:
        now += part.amount;
        break;
    case Operation::Raise:
        now = std::max<std::int64_t>(now, part.amount);
        break;
    case Operation::Lower:
        now = std::min<std::int64_t>(now, part.amount);
        break;
    case Operation::Set:
        now = part.amount;
        break;
    case Operation::AtLeast:
    case Operation::AtMost:
        return;
    }

    now = std::clamp<std::int64_t>(now, slot.low, slot.high);
}

/// What the doc says the values are: every write applied one by one, sorted by time, then device, then number.
std::vector<std::int64_t> sorted_result(std::span<const Slot> slots, std::vector<Write> writes) {
    std::ranges::sort(writes, {}, [](const Write& made) { return std::tuple(made.when, made.device, made.number); });
    std::vector<std::int64_t> out;

    for (const auto& slot : slots)
        out.push_back(slot.initial);

    for (const auto& made : writes) {
        for (const auto& part : made.parts)
            change(slots[part.slot], out[part.slot], part);
    }

    return out;
}

/// What the doc says a device shows: the answer it took, then each device's writes after it, those held whole in their
/// places and the rest together in the newest one's place.
std::int64_t expected_shown(const Held& held, const shared::Confirmation& answer, std::uint8_t slot,
                            const std::map<DeviceId, std::vector<Write>>& writes) {
    std::map<std::tuple<std::uint32_t, DeviceId, std::uint16_t>, std::vector<Part>> order;

    for (const auto& [device, all] : writes) {
        std::uint16_t counted = 0;

        for (const auto& counter : answer.counters)
            counted = counter.device == device ? counter.counted : counted;

        std::vector<Part> combined;
        const Write* newest = nullptr;

        for (auto i = counted; i < held.heard(device); ++i) {
            const auto whole = held.write(device, static_cast<std::uint16_t>(i + 1));
            std::vector<Part> parts;

            for (const auto& part : all[i].parts) {
                if (part.slot == slot)
                    parts.push_back(part);
            }

            if (whole) {
                require(*whole == all[i] && !newest && combined.empty(), "what is held whole has no gap");
                order[{all[i].when, device, all[i].number}] = parts;
            } else if (!parts.empty()) {
                newest = &all[i];
                combined.insert(combined.end(), parts.begin(), parts.end());
            }
        }

        if (newest)
            order[{newest->when, device, newest->number}] = combined;
    }

    std::int64_t out = answer.values[slot].value;

    for (const auto& [place, parts] : order) {
        for (const auto& part : parts) {
            if (std::get<0>(place) >= answer.values[slot].set_at)
                change(every_kind[slot], out, part);
        }
    }

    return out;
}

template <class Values> bool same(const Values& values, const std::vector<std::int64_t>& expected) {
    return std::ranges::equal(values, expected, {}, [](const shared::Value& now) { return now.value; });
}

/// Random writes to every kind by `devices` devices over half an hour, each device's own in order.
std::map<DeviceId, std::vector<Write>> random_writes(std::mt19937& random, unsigned devices, unsigned each) {
    std::map<DeviceId, std::vector<Write>> out;

    for (DeviceId device = 1; device <= devices; ++device) {
        std::uint32_t when = 0;

        for (std::uint16_t number = 1; number <= each; ++number) {
            when += 100 * (random() % (2 * 18'000 / each)); // Rounded, so that some coincide.
            Write made{.device = device, .number = number, .when = when + 100, .parts = {}};

            for (auto parts = 1 + random() % 2; parts; --parts) {
                const auto slot = static_cast<std::uint8_t>(random() % every_kind.size());
                made.parts.push_back({operation(every_kind[slot].kind), slot, static_cast<int>(random() % 41) - 20});
            }

            out[device].push_back(made);
        }
    }

    return out;
}

void any_delivery_gives_the_sorted_result() {
    for (unsigned seed = 1; seed <= 60; ++seed) {
        std::mt19937 random(seed);
        const auto devices = 1 + random() % 8;
        const auto writes = random_writes(random, devices, 40);
        const std::uint32_t set_at = 100 * (random() % 18'000);
        Order order(every_kind);
        std::vector<Write> counted;

        // Any device's next write, or one counted already; the organizer's change somewhere among them.
        for (std::size_t step = 0; counted.size() < devices * 40; ++step) {
            if (step == 50) {
                organize(order, set_at, {{Operation::Set, 1, 3}, {Operation::Set, 5, 12}, {Operation::Add, 2, 9}});
            }

            // Sometimes a device hands over many at once.
            const auto& one = writes.at(1 + random() % devices);

            for (auto burst = random() % 8 ? 1u : 20u; burst; --burst) {
                const auto next = order.counted(one[0].device);
                const auto& made = one[next && random() % 4 == 0 ? random() % next : std::min<std::size_t>(next, 39)];

                if (tell(order, made)) {
                    require(made.number == next + 1u, "only the next is counted");
                    counted.push_back(made);
                }
            }

            if (random() % 3)
                continue;

            auto expected = counted;

            if (step >= 50)
                expected.push_back(
                    {.device = shared::organizer,
                     .number = 1,
                     .when = set_at,
                     .parts = {{Operation::Set, 1, 3}, {Operation::Set, 5, 12}, {Operation::Add, 2, 9}}});

            require(same(order.values(), sorted_result(every_kind, expected)), "as if sorted first");
        }
    }
}

/// Devices that hear the root and each other at random, past the cap: none counts a write twice or ends differently.
void devices_settle_on_the_root() {
    for (unsigned seed = 1; seed <= 12; ++seed) {
        std::mt19937 random(seed);
        const unsigned devices = 8, each = seed % 2 ? 40 : 250;
        const auto writes = random_writes(random, devices, each);
        Order order(every_kind);
        std::vector<Held> held(devices, Held(every_kind));
        std::vector<shared::Confirmation> answers{order.confirm()};
        std::vector<shared::Confirmation> taken(devices, answers[0]);

        for (std::size_t step = 0; step < 6000; ++step) {
            const auto who = random() % devices;
            auto& one = held[who];
            const auto& source = writes.at(1 + random() % devices);

            switch (random() % 40) {
            case 0: {
                // The root hears a device's next few from anyone who holds them.
                for (unsigned i = 0; i < 3; ++i) {
                    if (const auto made = one.write(source[0].device, order.counted(source[0].device) + 1))
                        tell(order, *made);
                }

                answers.push_back(order.confirm());
                break;
            }
            case 1: {
                const auto& answer = answers[random() % answers.size()];
                one.confirm(answer);

                if (answer.number > taken[who].number)
                    taken[who] = answer;

                break;
            }
            default:
                for (unsigned i = 0; i < 3; ++i) {
                    const auto next = one.heard(source[0].device);
                    one.hold(source[random() % 4 && next < each ? next : random() % each]);
                }
            }

            require(one.writes() <= Held::cap, "never more than the cap");

            if (step % 96)
                continue;

            const auto slot = static_cast<std::uint8_t>(random() % every_kind.size());
            require(one.shown(slot) == expected_shown(one, taken[who], slot, writes), "what a device shows");
        }

        std::vector<Write> all;

        for (const auto& [device, made] : writes) {
            for (const auto& each_made : made) {
                tell(order, each_made);
                all.push_back(each_made);
            }
        }

        const auto expected = sorted_result(every_kind, all);
        require(same(order.values(), expected), "the root ends as if sorted first");

        for (auto& one : held) {
            one.confirm(order.confirm());
            require(places(one) == 0, "every write was counted");

            for (std::uint8_t slot = 0; slot < every_kind.size(); ++slot)
                require(one.shown(slot) == expected[slot], "every device shows the root's value");
        }
    }
}

/// Events test the bar before they hit it. What holds in the end is judged where each happened.
void conflicts_come_and_go() {
    Order order(bar);
    const auto conflicts_of = [](Order& of) {
        std::vector<std::uint32_t> out;
        of.conflicts([&](DeviceId, const shared::Entry& entry) { out.push_back(entry.when); });
        require(out.size() == of.conflicts(), "as many as listed");
        return out;
    };
    const auto conflicts = [&] { return conflicts_of(order); };
    const auto hit = [&](DeviceId device, std::uint16_t number, std::uint32_t when) {
        tell(order, write(device, number, when, -800));
        order.check({.device = device, .when = when, .write = number, .code = 1}, {Operation::AtLeast, 0, 1});
    };

    hit(west, 1, at(2));
    require(conflicts().empty(), "a hit's own write comes after its test");
    hit(east, 1, at(3));
    require(conflicts() == std::vector{at(3)}, "a hit on a dead boss");

    // The record before its write, and an event that writes nothing.
    order.check({.device = west, .when = at(4), .write = 2, .code = 1}, {Operation::AtMost, 0, 0});
    order.check({.device = west, .when = at(1), .write = 0, .code = 2}, {Operation::AtMost, 0, 799});
    require(conflicts() == std::vector{at(1), at(3)}, "in the order they happened");
    tell(order, write(west, 2, at(4), 700));
    require(conflicts() == std::vector{at(1), at(3)}, "judged before the write");

    tell(order, write(0xbb0000000004, 1, at(2, 30), 500));
    require(conflicts() == std::vector{at(1)}, "a late heal before the hit: the boss was alive");
    order.check({.device = 0xcc0000000005, .when = at(1), .write = 0, .code = 2}, {Operation::AtMost, 0, 1000});
    require(conflicts() == std::vector{at(1)}, "a test that holds changes nothing");

    Order other(bar);
    tell(other, write(west, 1, at(2), -800));
    other.check({.device = east, .when = at(3), .write = 0, .code = 1}, {Operation::AtLeast, 0, 1});
    require(other.conflicts() == 1 && !other.decide(east, at(2), shared::Decision::Dismiss) && !other.decide(west, at(2), shared::Decision::Dismiss) && other.decide(east, at(3), shared::Decision::Dismiss) &&
                other.conflicts() == 0,
            "dismissed");
    tell(other, write(west, 2, at(1), 100));
    tell(other, write(east, 1, at(1), -100));
    require(other.conflicts() == 0, "for good");
    tell(other, write(west, 3, at(1), 800));
    require(conflicts_of(other).empty() && other.conflicts() == 0, "also once it holds again,");
    tell(other, write(west, 4, at(1), -800));
    require(conflicts_of(other).empty() && other.conflicts() == 0, "and no longer does");

    // Two tests of one event are one conflict; one that holds is none to dismiss.
    Order both(bar);
    both.check({.device = west, .when = at(1), .write = 0, .code = 1}, {Operation::AtLeast, 0, 1});
    require(both.conflicts() == 0 && !both.decide(west, at(1), shared::Decision::Dismiss), "it holds");
    tell(both, write(east, 1, at(1), -800));
    both.check({.device = east, .when = at(1, 1), .write = 0, .code = 1}, {Operation::AtLeast, 0, 1});
    both.check({.device = east, .when = at(1, 1), .write = 0, .code = 1}, {Operation::AtLeast, 0, 100});
    require(both.conflicts() == 1, "an event, not its tests");

    // An event that wrote nothing comes between what its device wrote before and after it in the same millisecond.
    constexpr DeviceId south = 0xbb0000000004;
    tell(both, write(south, 1, at(5), 700));
    tell(both, write(south, 2, at(5), -700));
    both.check({.device = south, .when = at(5), .last = 1, .code = 1}, {Operation::AtLeast, 0, 700});
    require(both.conflicts() == 1, "after the heal, before the hit");
    both.check({.device = south, .when = at(5), .code = 2}, {Operation::AtMost, 0, 0});
    both.check({.device = south, .when = at(5), .last = 2, .code = 3}, {Operation::AtMost, 0, 0});
    require(both.conflicts() == 1, "before the one, after the other");
}

/// An event that tests the bar, changes it, and has a merge.
struct Tested {
    Order::Event event;
    Part test;
    std::optional<std::int32_t> change, merge;
    bool counted = false, checked = false; ///< The root has its write, its record.
};

void hear(Order& order, const Tested& made) {
    require(tell(order, write(made.event.device, made.event.write, made.event.when, *made.change)), "a write counts");
}

void check(Order& order, const Tested& made) {
    order.check(made.event, made.test);

    if (made.merge)
        order.check(made.event, {Operation::Add, 0, *made.merge});
}

/// A hit on a live boss, which is worth `merge` if it was dead.
Tested hit_at(DeviceId device, std::uint16_t number, std::uint32_t when, std::int32_t merge, shared::Application application) {
    return {.event = {.device = device, .when = when, .write = number, .code = 1, .application = application, .merges = true},
            .test = {Operation::AtLeast, 0, 1},
            .change = -800,
            .merge = merge};
}

/// The state of `device`'s event, as listed.
std::string state(Order& order, DeviceId device) {
    std::string out;
    order.conflicts([&](DeviceId id, const shared::Entry& entry) {
        if (id == device)
            out += !entry.merged ? "open" : entry.failed ? "merged" : "unneeded";
    });
    return out;
}

void merges() {
    using enum shared::Application;
    using enum shared::Decision;

    // By itself, once settled; a late write takes it back, and makes it again.
    Order order(bar);
    const auto late = hit_at(east, 1, at(3), 30, Auto);
    tell(order, write(west, 1, at(2), -800));
    hear(order, late);
    check(order, late);
    require(value(order) == 0 && order.conflicts(Auto) == 1 && state(order, east) == "open", "a hit of a dead boss");
    require(!order.unsettled(at(2, 59)) && order.unsettled(at(3)), "waits");
    auto number = order.number();
    order.settle(at(4));
    require(value(order) == 30 && order.number() > number && state(order, east) == "merged" && !order.conflicts(), "its merge");
    require(!order.unsettled(at(9)), "once");
    tell(order, write(0xbb0000000004, 1, at(1), 100));
    tell(order, write(0xbb0000000004, 2, at(2, 30), 500));
    require(value(order) == 0 && state(order, east).empty(), "it lived: a late heal");
    tell(order, write(0xbb0000000004, 3, at(2, 40), -700));
    require(value(order) == 30 && state(order, east) == "merged", "it did not: a late hit");
    require(order.decide(east, at(3), Dismiss) && value(order) == 0 && state(order, east).empty(), "the organizer takes it back");
    require(order.decide(east, at(3), Apply) && value(order) == 30, "or not");

    // Only when both are here, the record and the write.
    Order halves(bar);
    tell(halves, write(west, 1, at(2), -800));
    check(halves, late);
    halves.settle(at(4));
    require(value(halves) == 0 && state(halves, east) == "open", "not before the write is heard");
    require(halves.unheard(east, at(3)) && !halves.decide(east, at(3), Apply), "nor by hand");
    hear(halves, late);
    require(value(halves) == 30 && state(halves, east) == "merged", "then at once");

    // By hand; it stands, whatever is heard.
    Order manual(bar);
    const auto high = hit_at(east, 1, at(3), 30, ManualHighSeverity), low = hit_at(0xbb0000000004, 1, at(4), 5, ManualLowSeverity);
    tell(manual, write(west, 1, at(2), -800));

    for (const auto& made : {high, low}) {
        hear(manual, made);
        check(manual, made);
    }

    manual.settle(at(9));
    require(value(manual) == 0 && manual.conflicts(ManualHighSeverity) == 1 && manual.conflicts(ManualLowSeverity) == 1, "both wait");
    number = manual.number();
    // What the fix would make of the value, as the console lists it; it follows what is heard later.
    const auto fixes = [&] {
        std::vector<std::int32_t> out;
        manual.list([&](DeviceId, const shared::Entry&, const std::vector<std::int32_t>& fixed) { out.push_back(fixed.empty() ? -1 : fixed[0]); });
        return out;
    };
    require(fixes() == std::vector{0, 5}, "of each");
    tell(manual, write(0xcc0000000005, 1, at(8), 990));
    require(fixes() == std::vector{990, 995} && manual.number() > number, "by as much");
    tell(manual, write(0xcc0000000005, 2, at(8), 9));
    require(fixes() == std::vector{999, 1000}, "within its range");
    tell(manual, write(0xcc0000000005, 3, at(8), -999));
    number = manual.number();
    require(manual.decide(east, at(3), Apply) && manual.number() > number, "applied");
    require(fixes() == std::vector{-1}, "and is listed as that");
    require(value(manual) == 0 && state(manual, east) == "merged" && state(manual, 0xbb0000000004).empty(), "so the next hits it");
    require(!manual.decide(east, at(3), Apply) && !manual.decide(0xbb0000000004, at(4), Apply), "once");
    tell(manual, write(west, 2, at(1), 100));
    tell(manual, write(west, 3, at(2, 10), 400));
    require(value(manual) == 0 && state(manual, east) == "unneeded", "not needed any more, but it stands");
    require(manual.decide(east, at(3), Dismiss) && state(manual, east).empty(), "until taken back");

    // Two that make each other fail: if one is merged, the other holds.
    Order chain(bar);
    auto first = hit_at(west, 1, at(2), 0, Auto), second = hit_at(east, 1, at(3), 0, Auto);
    first.merge.reset();
    first.event.merges = false;
    tell(chain, write(0xbb0000000004, 1, at(1), -800));
    tell(chain, write(0xbb0000000004, 2, at(1, 30), 300));

    for (const auto& made : {first, second}) {
        hear(chain, made);
        check(chain, made);
    }

    chain.settle(at(4));
    require(value(chain) == 0 && state(chain, west).empty() && state(chain, east) == "merged", "the second fails by the first");
    tell(chain, write(0xbb0000000004, 3, at(1, 40), -300));
    require(state(chain, west) == "open" && state(chain, east) == "merged", "both fail without the heal");
    tell(chain, write(0xbb0000000004, 4, at(2, 30), 100));
    require(value(chain) == 0 && state(chain, east).empty(), "the second holds by a heal between");

    // One that wrote nothing, with a merge that does.
    Order quiet(bar);
    auto look = hit_at(east, 0, at(3), 30, Auto);
    tell(quiet, write(west, 1, at(2), -800));
    check(quiet, look);
    quiet.settle(at(3));
    require(value(quiet) == 30, "merged");

    // Two of them in one millisecond, of which one was right.
    Order two(bar);
    auto right = hit_at(east, 0, at(3), 7, Auto);
    right.event.code = 2;
    right.test = {Operation::AtMost, 0, 30};
    tell(two, write(west, 1, at(2), -800));
    check(two, look);
    check(two, right);
    two.settle(at(3));
    require(value(two) == 30 && state(two, east) == "merged", "each for itself");

    // Two that settle at once, minutes apart, the first of which makes no difference.
    Order apart(bar);
    tell(apart, write(west, 1, at(1), -800));

    for (const auto& made : {hit_at(east, 1, at(2), 0, Auto), hit_at(east, 2, at(4), 30, Auto)}) {
        hear(apart, made);
        check(apart, made);
    }

    apart.settle(at(5));
    require(value(apart) == 30 && state(apart, east) == "mergedmerged", "both merged");

    // A postcondition: what the hit left. Another hit in its millisecond, of a higher device, comes later.
    Order left(bar);
    auto spare = hit_at(east, 1, at(3), 30, Auto);
    spare.test.operation = Operation::AtLeastAfter;
    check(left, spare);
    left.settle(at(4));
    require(value(left) == 800 && left.conflicts() == 0, "not judged before its write is heard");
    tell(left, write(west, 1, at(2), 1));
    tell(left, write(0xbb0000000004, 1, at(3), -100));
    hear(left, spare);
    require(value(left) == 0 && left.conflicts() == 0, "one left");
    tell(left, write(west, 2, at(2, 30), -1));
    require(value(left) == 730 && state(left, east) == "merged", "none left: it was never hit");
}

/// Writes, records, settling and the organizer's decisions, in any order. The values are always those of going through
/// the events one by one; they never change under the same number; and a root that boots has the same from its journal.
void merges_at_random() {
    for (unsigned seed = 0; seed < 300; ++seed) {
        std::mt19937 random(seed);
        const std::array devices{west, east, DeviceId{0xbb0000000004}};
        std::vector<Tested> events;

        for (const auto device : devices) {
            std::uint32_t when = 0;

            for (std::uint16_t number = 1; number <= 8; ++number) {
                when += 1 + random() % at(1);
                const auto low = random() % 2 == 0;
                const bool merges = random() % 4;
                events.push_back({.event = {.device = device, .when = when, .write = number, .code = 1,
                                            .application = static_cast<shared::Application>(random() % 3), .merges = merges},
                                  .test = {static_cast<Operation>((low ? 5 : 6) + random() % 2 * 2), 0, static_cast<std::int32_t>(random() % 1000)},
                                  .change = static_cast<std::int32_t>(random() % 800) - 400,
                                  .merge = merges && random() % 3 ? std::optional(static_cast<std::int32_t>(random() % 800) - 400) : std::nullopt});

                if (!events.back().event.merges)
                    events.back().event.application = shared::Application::ManualHighSeverity;
            }
        }

        struct Ruled {
            bool applied = false, dismissed = false;
        };
        std::map<std::pair<DeviceId, std::uint32_t>, Ruled> ruled;
        std::vector<std::function<void(Order&)>> journal;
        std::uint32_t settled = 0;
        Order order(bar);
        std::size_t open = 0;

        // By its meaning: each event in turn, its merge instead if that applies.
        const auto expected = [&] {
            std::vector<const Tested*> in;

            for (const auto& made : events) {
                if (made.counted || made.checked)
                    in.push_back(&made);
            }

            std::ranges::sort(in, {}, [](const Tested* made) { return std::tuple(made->event.when, made->event.device); });
            std::int32_t value = 800;
            open = 0;

            for (const auto* made : in) {
                const auto& [event, test, change, merge, counted, checked] = *made;
                const auto after = shared::after(test.operation);
                const auto tested = after ? std::clamp(value + *change, 0, 1000) : value;
                const auto fails = checked && (counted || !after) && (shared::at_least(test.operation) ? tested < test.amount : tested > test.amount);
                const auto& ruling = ruled[{event.device, event.when}];
                const auto itself = fails && !ruling.dismissed && event.application == shared::Application::Auto && event.when <= settled;
                const auto merged = checked && counted && event.merges && (ruling.applied || itself);
                open += fails && !ruling.dismissed && !merged;

                if (const auto add = merged ? merge : counted ? change : std::nullopt)
                    value = std::clamp(value + *add, 0, 1000);
            }

            return value;
        };
        const auto act = [&](std::function<void(Order&)> what) {
            journal.push_back(what);
            what(order);
        };

        for (int step = 0; step < 100; ++step) {
            const auto number = order.number();
            const auto before = value(order);
            auto& made = events[random() % events.size()];

            switch (random() % 4) {
            case 0:
                if (order.counted(made.event.device) + 1 == made.event.write) {
                    made.counted = true;
                    act([made](Order& to) { hear(to, made); });
                }
                break;
            case 1:
                if (!std::exchange(made.checked, true))
                    act([made](Order& to) { check(to, made); });
                break;
            case 2:
                if (const auto until = static_cast<std::uint32_t>(random() % at(8)); order.unsettled(until)) {
                    settled = std::max(settled, until);
                    act([until](Order& to) { to.settle(until); });
                }
                break;
            case 3:
                const auto apply = random() % 2 == 0;
                const auto decision = apply ? shared::Decision::Apply : shared::Decision::Dismiss;

                const auto listed = order.conflicts();
                const auto preview = order.preview(made.event.device, made.event.when);
                require(order.number() == number && order.conflicts() == listed && value(order) == before, "a preview changes nothing");

                const auto decided = order.decide(made.event.device, made.event.when, decision);
                require(!apply || decided == !preview.empty(), "where there is something to apply");
                require(!apply || !decided || preview[0].value == value(order), "it tells what applying does");

                if (decided) {
                    ruled[{made.event.device, made.event.when}] = {.applied = apply, .dismissed = !apply};
                    journal.push_back([event = made.event, decision](Order& to) { to.decide(event.device, event.when, decision); });
                }
                break;
            }

            require(value(order) == expected(), "what happened, with the merges");
            require(order.conflicts() == open, "what is left to decide");
            require(value(order) == before || order.number() > number, "nothing changes under one number");
        }

        Order booted(bar);

        for (const auto& what : journal)
            what(booted);

        require(value(booted) == value(order) && booted.number() == order.number() && booted.conflicts() == order.conflicts(),
                "a root that boots has the same");
    }
}


/// Artefacts, class 1, each charged or not: its field 3, the count of those charged, and of their charge (class 2's
/// field 0, two bytes) the sum, largest and smallest of those over 10.
const shared::Devices artefacts{
    .fields = {{.cls = 1, .index = 3, .low = 0, .high = 1}, {.cls = 2, .index = 0, .low = 0, .high = 1000}},
    .counts = {{.of = shared::Count::Of::Count, .cls = 1, .field = 0, .where = {{.field = 0, .low = 1, .high = 1}}},
               {.of = shared::Count::Of::Sum, .cls = 2, .field = 1, .where = {{.field = 1, .low = 11, .high = 1000}}},
               {.of = shared::Count::Of::Max, .cls = 2, .field = 1, .where = {{.field = 1, .low = 11, .high = 1000}}},
               {.of = shared::Count::Of::Min, .cls = 2, .field = 1, .where = {{.field = 1, .low = 11, .high = 1000}}}},
};

constexpr DeviceId artefact(std::size_t i) {
    return 0xcc0000000000 + i + 1;
}

/// A device sets its own value of field `field`.
Write own(DeviceId device, std::uint16_t number, std::uint32_t when, std::int32_t value, std::uint8_t field = 0) {
    return {.device = device, .number = number, .when = when, .parts = {{Operation::Own, field, value}}};
}

/// Of the doc: at 10:00 an artefact sees 10 charged and unlocks; at 10:20 one comes back that lost its charge at 9:50.
void a_late_loss_makes_a_conflict() {
    Order order({}, artefacts);

    for (std::size_t i = 0; i < 10; ++i)
        require(tell(order, own(artefact(i), 1, at(9, i), 1)), "charged by 9:00");

    require(order.work_out(0) == 10, "ten are charged");
    order.check({.device = artefact(0), .when = at(600), .last = 1, .code = 7}, {Operation::AtLeast, 0, 10});
    require(order.conflicts() == 0, "the unlock holds");

    require(order.count(own(artefact(9), 2, at(590), 0), at(620)), "one lost its charge at 9:50");
    require(order.work_out(0) == 9 && order.conflicts() == 1, "at 10:00 there were 9: a conflict");

    require(order.count(own(artefact(9), 3, at(595), 1), at(621)), "and had it back at 9:55");
    require(order.conflicts() == 0, "so there were 10 after all");

    require(order.count(own(artefact(9), 4, at(600, 1), 0), at(622)), "a loss just after");
    require(order.conflicts() == 0, "changes nothing");
}

void counts_sum_max_min() {
    Order order({}, artefacts);
    require(order.work_out(1) == 0 && order.work_out(2) == 0 && order.work_out(3) == 1000, "of nobody");

    for (const auto [i, charge] : {std::pair{0, 5}, {1, 300}, {2, 20}, {3, 700}})
        require(tell(order, own(artefact(i), 1, at(1, i), charge, 1)), "a charge");

    require(order.work_out(1) == 1020 && order.work_out(2) == 700 && order.work_out(3) == 20, "over 10: 300, 20, 700");
    require(order.work_out(0) == 0, "none of class 1");
    require(!tell(order, own(artefact(0), 2, at(2), 1, 0)), "a device has one class");
    require(!tell(order, own(artefact(5), 1, at(2), 1, 2)), "and only its fields");
}

/// The values of devices travel in the root's answer, and a device counts them with what it holds.
void counts_on_a_device() {
    Order order({}, artefacts);
    Held held({}, artefact(0), artefacts);
    std::vector<Write> writes{own(artefact(0), 1, at(1), 1), own(artefact(1), 1, at(1, 1), 1),
                              own(artefact(2), 1, at(1, 2), 1), own(artefact(3), 1, at(1, 3), 700, 1)};

    for (const auto& made : writes) {
        require(held.hold(made) && tell(order, made), "held and counted");
    }

    require(held.shown(0) == 3 && held.shown(2) == 700, "three charged, one charge of 700");
    require(held.hold(own(artefact(1), 2, at(2), 0)) && held.shown(0) == 2, "one less, held");

    std::array<std::uint8_t, 1447> bytes{};
    const auto size = shared::AnswerFrame::write(bytes, 5, shared::AnswerFrame::tag, order.confirm());
    const auto answer = size ? shared::AnswerFrame::read(std::span(bytes).first(*size), 5) : std::nullopt;
    require(answer && answer->counters.size() == 4 && answer->counters[3].owns == 2 && answer->counters[3].own == 700,
            "the answer carries each device's values, as wide as they are");

    held.confirm(*answer);
    require(held.writes() == 1 && held.shown(0) == 2 && held.shown(2) == 700, "the root's, and the one it lacks");

    Held other({}, artefact(7), artefacts);
    other.confirm(*answer);
    require(other.shown(0) == 3 && other.shown(1) == 700, "a device that heard none of them counts the answer");

    // 100 devices of one byte fit one answer.
    Order crowd({}, artefacts);

    for (std::size_t i = 0; i < 100; ++i)
        tell(crowd, own(artefact(i), 1, at(1, i), 1));

    require(shared::AnswerFrame::write(bytes, 5, shared::AnswerFrame::tag, crowd.confirm()).has_value(), "one frame");
}

/// Writes of values of devices, late and in any order, and tests of a count: the conflicts are those of going through
/// them sorted.
void counts_in_any_order() {
    for (unsigned seed = 0; seed < 200; ++seed) {
        std::mt19937 random(seed);
        std::vector<std::vector<Write>> writes(6);

        for (std::size_t i = 0; i < writes.size(); ++i) {
            std::uint32_t when = random() % at(1);

            for (std::uint16_t number = 1; number <= 6; ++number) {
                writes[i].push_back(own(artefact(i), number, when, static_cast<std::int32_t>(random() % 2)));
                when += 1 + random() % at(1);
            }
        }

        struct Test {
            std::uint32_t when;
            Part part;
        };
        std::vector<Test> tests;

        for (int i = 0; i < 20; ++i)
            tests.push_back({static_cast<std::uint32_t>(random() % at(7)),
                             {random() % 2 ? Operation::AtLeast : Operation::AtMost, 0, static_cast<std::int32_t>(random() % 7)}});

        // What the doc says: at each test, the last value each device wrote before it.
        std::size_t expected = 0;

        for (const auto& test : tests) {
            std::int32_t charged = 0;

            for (const auto& device : writes) {
                const auto last = std::ranges::find_if(device.rbegin(), device.rend(), [&](const Write& made) {
                    return made.when <= test.when;
                });
                charged += last != device.rend() && last->parts[0].amount == 1;
            }

            expected += shared::at_least(test.part.operation) ? charged < test.part.amount : charged > test.part.amount;
        }

        Order order({}, artefacts);
        std::vector<std::size_t> next(writes.size());
        std::size_t left = writes.size() * 6, checked = 0;

        while (left || checked < tests.size()) {
            const auto pick = random() % (writes.size() + 1);

            if (pick == writes.size() && checked < tests.size()) {
                const auto& test = tests[checked++];
                order.check({.device = artefact(9), .when = test.when, .code = 1}, test.part);
            } else if (pick < writes.size() && next[pick] < 6) {
                require(tell(order, writes[pick][next[pick]++]), "counted");
                --left;
            }
        }

        require(order.conflicts() == expected, "the conflicts of the sorted writes");
    }
}

/// A full table counts what comes, last, and tests nothing any more.
void a_full_table() {
    Order order({}, artefacts, 4);
    require(tell(order, own(artefact(0), 1, at(1), 1)) && tell(order, own(artefact(1), 1, at(2), 1)), "two");
    order.check({.device = artefact(2), .when = at(3), .code = 1}, {Operation::AtLeast, 0, 3});
    require(order.conflicts() == 1 && order.entries() == 3 && !order.full(), "one conflict");
    require(tell(order, own(artefact(2), 1, at(4), 1)) && order.entries() == 4, "the last place");
    require(tell(order, own(artefact(3), 1, at(1), 1)) && order.full() && order.entries() == 4, "full");
    require(order.work_out(0) == 4 && order.counted(artefact(3)) == 1, "yet counted");
    order.check({.device = artefact(4), .when = at(5), .code = 1}, {Operation::AtLeast, 0, 9});
    require(order.conflicts() == 1, "and nothing more tested");
}
/// Once full, a smaller write that would fit, even a late one, counts last as well: the values counted while full stay.
void full_stays_full() {
    const std::array sum{Slot{.kind = Kind::Sum}};
    Order order(sum, {}, 5);

    for (std::uint16_t n = 1; n <= 4; ++n)
        require(tell(order, write(west, n, at(n), 1)), "four in the table");

    require(order.count({.device = east, .number = 1, .when = at(6), .parts = {{Operation::Add, 0, 100}, {Operation::Add, 0, 100}}},
                        at(6)) &&
                order.full() && value(order) == 204,
            "two parts do not fit: counted last");
    require(order.count(write(artefact(0), 1, at(2, 30), 1), at(7)) && order.entries() == 4, "a late one-part write too");
    require(value(order) == 205, "and nothing counted while full is lost");
    order.check({.device = artefact(1), .when = at(8), .code = 1}, {Operation::AtLeast, 0, 1000});
    require(order.entries() == 4 && order.conflicts() == 0, "a test that would fit is not made");
}

/// A merge that takes an event's place keeps the device's own values that the event wrote.
void a_merge_keeps_own_values() {
    const std::array hp{Slot{.kind = Kind::Bounded, .initial = 100, .low = 0, .high = 1000}};
    Order order(hp, artefacts);
    require(order.count({.device = artefact(0), .number = 1, .when = at(5), .event = 3,
                         .parts = {{Operation::Add, 0, -100}, {Operation::Own, 0, 1}}},
                        at(5)),
            "a hit that charges the device itself");
    order.check({.device = artefact(0), .when = at(5), .write = 1, .code = 3, .application = shared::Application::Auto, .merges = true},
                {Operation::AtLeast, 0, 100});
    require(order.work_out(0) == 1 && value(order) == 0 && order.conflicts() == 0, "hit and charged");
    require(order.count({.device = artefact(1), .number = 1, .when = at(4), .event = 3, .parts = {{Operation::Add, 0, -100}}},
                        at(6)) &&
                order.conflicts() == 1,
            "an earlier hit heard late: its precondition fails");
    order.settle(at(10));
    require(order.conflicts() == 0 && order.work_out(0) == 1, "merged by itself, the device is still charged");
}

/// Measured, not tested: a root's table after 8 hours of 100 devices that each change their value every 30 s and test
/// a count with it, and how long a write 8 hours late takes.
void eight_hours() {
    constexpr std::size_t devices = 100;
    constexpr std::uint32_t hours = 8, every = 30'000;
    Order order({}, artefacts);
    std::vector<std::uint16_t> numbers(devices);
    const auto started = std::chrono::steady_clock::now();
    std::size_t writes = 0;

    for (std::uint32_t when = 0; when < hours * 3'600'000 && !order.full(); when += every / devices) {
        const auto i = writes % devices;
        const auto number = ++numbers[i];
        const auto value = number % 2;
        require(tell(order, own(artefact(i), number, when, value)), "counted");
        order.check({.device = artefact(i), .when = when, .write = number, .code = 1},
                    {value ? Operation::AtMost : Operation::AtLeast, 0, value ? 100 : 0});
        ++writes;

        if (when % 60'000 == 0)
            order.confirm();
    }

    const auto spent = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const auto late = std::chrono::steady_clock::now();
    require(tell(order, own(artefact(devices), 1, 1, 1)), "late");
    order.check({.device = artefact(devices), .when = 1, .write = 1, .code = 1}, {Operation::AtMost, 0, 100});
    const auto conflicts = order.conflicts();
    const auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - late).count();
    std::cout << writes << " writes in " << hours << " h: " << order.entries() << " of " << order.capacity()
              << " entries, " << order.capacity() * sizeof(shared::Entry) / 1024 << " KB reserved, "
              << order.saved_bytes() / 1024 << " KB of saved minutes"
              << (order.full() ? ", full" : "") << "; " << spent << " s to count them; a write 8 h late "
              << took << " ms, " << conflicts << " conflicts\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "eight-hours") {
        eight_hours();
        return 0;
    }

    every_kind_changes_its_way();
    sums_do_not_wrap();
    write_bytes();
    late_write_takes_its_place();
    same_time_goes_by_device();
    counted_once();
    counted_writes_are_forgotten();
    two_groups();
    clamped_in_order();
    organizer_sets();
    hands_over_past_the_cap();
    half_counted();
    full_of_pairs();
    combined_latest_is_the_newest();
    set_and_combined();
    root_restarts();
    answer_since();
    wrong_clock();
    same_moment_as_a_set();
    too_many();
    effects_combine_exactly();
    combined_bar_keeps_its_clamps();
    any_delivery_gives_the_sorted_result();
    devices_settle_on_the_root();
    conflicts_come_and_go();
    merges();
    merges_at_random();
    a_late_loss_makes_a_conflict();
    counts_sum_max_min();
    counts_on_a_device();
    counts_in_any_order();
    a_full_table();
    full_stays_full();
    a_merge_keeps_own_values();
    std::cout << "Shared value tests passed\n";
}
