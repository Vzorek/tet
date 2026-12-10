// Shared values: the root's order of writes, and a device's held writes on top of the root's answer.
#include "bricks/tet/shared/held.hpp"
#include "bricks/tet/shared/order.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <source_location>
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
                     .parts = {{Operation::Add, 3, -100}, {Operation::Set, 255, 1 << 30}, {Operation::Local, 1, 4}}};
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

/// The doc's worked example, tet/docs/shared-state.md#worked-example-two-groups-one-health-bar.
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
            // Two changes and a local value take a write's one place.
            auto made = write(1 + i % devices, static_cast<std::uint16_t>(1 + i / devices), 1000 + i, 1);
            made.parts.push_back({Operation::Add, 5, -1});
            made.parts.push_back({Operation::Local, 0, 7});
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
        require(held.hold(made) && held.shown(0) == value(order), "a run of hits and heals combines exactly");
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
    case Operation::Local:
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

/// Local values stay with a write and change nothing.
void local_values_are_carried() {
    Write made = write(west, 1, 1000, -100);
    made.event = 9;
    made.parts.push_back({Operation::Local, 0, 77});
    Order order(bar);
    Held held(bar);
    require(tell(order, made) && held.hold(made), "taken");
    require(value(order) == 700 && held.shown(0) == 700, "a local value changes nothing");
    require(held.write(west, 1) == made, "it is handed over whole");

    made.parts.clear();
    made.number = 2;
    require(!tell(order, made) && !held.hold(made), "a write of nothing is refused");
}

} // namespace

int main() {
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
    local_values_are_carried();
    std::cout << "Shared value tests passed\n";
}
