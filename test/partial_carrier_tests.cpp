// Game with a partial root frames, LVar table, neighborhood and the state carrier (tet/docs/partial-root-games.md, step
// 6).

#include "bricks/tet/partial/frames.hpp"
#include "bricks/tet/partial/lvar_table.hpp"
#include "bricks/tet/partial/neighborhood.hpp"
#include "bricks/tet/partial/state_carrier.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <source_location>
#include <vector>

namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::bayou::LvarKind;
using bricks::tet::bayou::Observation;
using Bytes = std::vector<std::uint8_t>;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

template <class Frame> Bytes encode(const Frame& frame) {
    Bytes out(tet::frame_bytes);
    const auto size = frame.write(out);
    require(size.has_value(), "the frame encodes");
    out.resize(*size);
    return out;
}

/// Every proper prefix of a frame, and the frame with a byte after it, are refused.
template <class Read> void refuses_cuts(const Bytes& bytes, Read read) {
    for (std::size_t size = 0; size < bytes.size(); ++size)
        require(!read(std::span(bytes).first(size)), "a truncated frame is refused");

    auto longer = bytes;
    longer.push_back(0);
    require(!read(longer), "a frame with trailing bytes is refused");
}

partial::DataWords layout() {
    partial::DataWords out{};
    out.fill(partial::undeclared);
    out[1] = 1;
    out[2] = 3;
    out[3] = 0;
    return out;
}

void state_frames() {
    partial::StateFrame frame{.run = 7, .owner = 3, .sequence = 300, .digest = 0xdeadbeef};
    require(frame.add(partial::StateFrame::Value{.index = 2, .value = 1}) &&
                frame.add(partial::StateFrame::Value{.index = 5, .value = 70'000}),
            "values fit");
    require(frame.add(partial::StateFrame::Component{.owner = 4, .slot = 1, .value = 9}) &&
                frame.add(partial::StateFrame::Component{.owner = 0, .slot = 0, .value = 1}),
            "components fit");
    require(!frame.add(partial::StateFrame::Component{.owner = tet::max_owner + 1, .slot = 0, .value = 1}),
            "an owner past two varint bytes is refused");

    const auto bytes = encode(frame);
    require(bytes.size() == frame.bytes(), "bytes() is the encoded size");
    const auto read = partial::StateFrame::read(bytes);
    require(read && read->run == 7 && read->owner == 3 && read->sequence == 300 && read->digest == 0xdeadbeef,
            "the header round-trips");
    require(std::ranges::equal(read->beacon(), frame.beacon()) && std::ranges::equal(read->entries(), frame.entries()),
            "values and components round-trip");
    refuses_cuts(bytes, [](auto span) { return partial::StateFrame::read(span); });

    // Owner 0 is no device; a varint with a redundant zero byte is not the canonical encoding.
    auto ownerless = bytes;
    ownerless[2] = 0;
    require(!partial::StateFrame::read(ownerless), "owner 0 is refused");
    const Bytes padded{partial::StateFrame::tag, 0x87, 0x00, 3};
    require(!partial::StateFrame::read(padded), "a non-canonical varint is refused");

    // The worst case: every header number at its widest, as many widest components as fit.
    partial::StateFrame worst{.run = 0xffffffffu, .owner = tet::max_owner, .sequence = 0xffffffffu, .digest = 1};
    require(worst.bytes() == partial::beacon_fixed_bytes, "the widest header is the build's fixed bytes");
    const partial::StateFrame::Component widest{.owner = tet::max_owner, .slot = 255, .value = 0xffffffffu};

    while (worst.bytes() + partial::StateFrame::bytes(widest) <= tet::frame_bytes)
        require(worst.add(widest), "a component that fits is taken");

    require(encode(worst).size() <= tet::frame_bytes && partial::StateFrame::read(encode(worst)).has_value(),
            "the fullest frame fits one datagram and decodes");
}

void message_frames() {
    const auto types = layout();
    partial::RequestFrame request{.run = 2, .owner = 9, .first = 5};
    require(request.requests.add(1, std::array{1u}) && request.requests.add(2, std::array{7u, 300u, 1'000'000u}) &&
                request.requests.add(3, std::span<const std::uint32_t>{}),
            "requests fit");

    const auto bytes = encode(request);
    require(bytes.size() == request.bytes(), "bytes() is the encoded size");
    const auto read = partial::RequestFrame::read(bytes, types);
    require(read && read->owner == 9 && read->first == 5 && read->requests.count == 3, "a request frame round-trips");
    require(read->requests.type(1) == 2 && std::ranges::equal(read->requests.data(1), std::array{7u, 300u, 1'000'000u}),
            "request data round-trip");
    refuses_cuts(bytes, [&](auto span) { return partial::RequestFrame::read(span, types); });

    auto undeclared = types;
    undeclared[2] = partial::undeclared;
    require(!partial::RequestFrame::read(bytes, undeclared), "a type the package does not declare is refused");

    partial::NoticesFrame notices{.run = 2, .first = 11};
    require(notices.notices.add(2, std::array{1u, 2u, 3u}) && notices.notices.add(1, std::array{0u}), "notices fit");
    const auto notice_bytes = encode(notices);
    const auto notices_read = partial::NoticesFrame::read(notice_bytes, types);
    require(notices_read && notices_read->first == 11 && notices_read->notices.count == 2 &&
                std::ranges::equal(notices_read->notices.data(0), std::array{1u, 2u, 3u}),
            "a notices frame round-trips");
    refuses_cuts(notice_bytes, [&](auto span) { return partial::NoticesFrame::read(span, types); });

    // Header worst cases are the build's fixed bytes: a lone request or notice with no data.
    partial::RequestFrame lone{.run = 0xffffffffu, .owner = tet::max_owner, .first = 0xffffffffu};
    require(lone.requests.add(3, std::span<const std::uint32_t>{}) && lone.bytes() == partial::request_fixed_bytes,
            "a lone request's widest header");
    partial::NoticesFrame lone_notice{.run = 0xffffffffu, .first = 0xffffffffu};
    require(lone_notice.notices.add(3, std::span<const std::uint32_t>{}) &&
                lone_notice.bytes() == partial::notice_fixed_bytes,
            "a lone notice's widest header");
}

void ack_and_fetch_frames() {
    tet::AckFrame ack{.run = 0xffffffffu};

    for (std::uint32_t i = 0; i < tet::AckFrame::max_owners; ++i)
        require(ack.add({.owner = tet::max_owner - i, .sequence = 0xffffffffu}), "an ack entry fits");

    require(!ack.add({.owner = 1, .sequence = 1}), "past max_owners an ack entry is refused");
    const auto bytes = encode(ack);
    require(bytes.size() <= tet::frame_bytes, "the fullest ack fits one datagram");
    const auto read = tet::AckFrame::read(bytes);
    require(read && std::ranges::equal(read->entries(), ack.entries()), "an ack frame round-trips");
    refuses_cuts(bytes, [](auto span) { return tet::AckFrame::read(span); });

    const partial::FetchFrame fetch{.run = 0xffffffffu, .first = 0xffffffffu, .count = 255};
    const auto fetch_bytes = encode(fetch);
    require(fetch_bytes.size() == partial::FetchFrame::max_bytes, "the widest fetch is 12 bytes");
    require(partial::FetchFrame::read(fetch_bytes) == fetch, "a fetch frame round-trips");
    refuses_cuts(fetch_bytes, [](auto span) { return partial::FetchFrame::read(span); });

    Bytes none(tet::frame_bytes);
    require(!partial::FetchFrame{.run = 1, .first = 1, .count = 0}.write(none), "a fetch for nothing is not sent");
    require(!partial::FetchFrame::read(Bytes{partial::FetchFrame::tag, 1, 1, 0}), "a fetch for nothing is refused");
}

// Slots: a Flag, a Max to 300, a counter, and a KeyedCounter with keys 0 and 1.
const std::array slots{
    partial::LvarTable::Slot{.code = 10, .key = 0, .kind = LvarKind::Flag},
    partial::LvarTable::Slot{.code = 11, .key = 0, .kind = LvarKind::Max, .max = 300},
    partial::LvarTable::Slot{.code = 12, .key = 0, .kind = LvarKind::Counter},
    partial::LvarTable::Slot{.code = 13, .key = 0, .kind = LvarKind::Keyed},
    partial::LvarTable::Slot{.code = 13, .key = 1, .kind = LvarKind::Keyed},
};

using Entries = std::vector<partial::LvarTable::Entry>;

Entries sorted(const partial::LvarTable& table) {
    Entries out;

    for (std::size_t i = 0; i < table.size(); ++i)
        out.push_back(table.entry(i));

    std::ranges::sort(out, [](const auto& a, const auto& b) {
        return std::tie(a.slot, a.owner, a.value) < std::tie(b.slot, b.owner, b.value);
    });
    return out;
}

void lvar_table() {
    // Components grow; some arrive late, repeated, or smaller than one already joined.
    const Entries joins{
        {.owner = 0, .slot = 0, .value = 1},  {.owner = 0, .slot = 1, .value = 120},
        {.owner = 0, .slot = 1, .value = 90}, {.owner = 3, .slot = 2, .value = 2},
        {.owner = 3, .slot = 2, .value = 5},  {.owner = 4, .slot = 2, .value = 7},
        {.owner = 3, .slot = 3, .value = 1},  {.owner = 4, .slot = 4, .value = 10},
        {.owner = 4, .slot = 4, .value = 10}, {.owner = 0, .slot = 1, .value = 300},
        {.owner = 5, .slot = 2, .value = 0},
    };

    partial::LvarTable reference(slots);

    for (const auto& entry : joins)
        reference.join(entry);

    require(reference.value(0) == 1 && reference.value(1) == 300 && reference.value(2) == 12 &&
                reference.value(3) == 1 && reference.value(4) == 10,
            "joined values: flag, max, counter sum, keyed slots");
    require(reference.size() == 6, "zero values are not entries");
    require(reference.slot_of(13, 1) == std::uint8_t{4} && !reference.slot_of(13, 2),
            "slots are found by code and key");

    // Every order, repeated, gives the same table and digest.
    std::mt19937 shuffle(5);

    for (int round = 0; round < 50; ++round) {
        auto order = joins;
        order.insert(order.end(), joins.begin(), joins.begin() + round % joins.size());
        std::ranges::shuffle(order, shuffle);
        partial::LvarTable table(slots);

        for (const auto& entry : order)
            table.join(entry);

        require(sorted(table) == sorted(reference) && table.digest() == reference.digest(),
                "the same table and digest in every order");
    }

    partial::LvarTable table(slots);
    require(table.join({.owner = 1, .slot = 0, .value = 1}) == partial::LvarTable::Join::Invalid,
            "a flag has no writer");
    require(table.join({.owner = 0, .slot = 0, .value = 2}) == partial::LvarTable::Join::Invalid, "a flag is 0 or 1");
    require(table.join({.owner = 0, .slot = 1, .value = 301}) == partial::LvarTable::Join::Invalid,
            "a max keeps its range");
    require(table.join({.owner = 0, .slot = 2, .value = 1}) == partial::LvarTable::Join::Invalid,
            "a counter names its writer");
    require(table.join({.owner = 1, .slot = 5, .value = 1}) == partial::LvarTable::Join::Invalid, "no such slot");
    require(table.size() == 0 && table.digest() == 0, "invalid entries change nothing");

    // News is passed on once, and again when the entry grows before it went out.
    require(table.join({.owner = 2, .slot = 2, .value = 3}) == partial::LvarTable::Join::Learned && table.has_news(),
            "a new entry is news");
    const auto news = table.news();
    require(table.join({.owner = 2, .slot = 2, .value = 4}) == partial::LvarTable::Join::Learned, "it grows");
    table.passed_on(*news);
    require(table.has_news() && table.news()->value == 4, "what went out was older: still news");
    table.passed_on(*table.news());
    require(!table.has_news() && table.join({.owner = 2, .slot = 2, .value = 4}) == partial::LvarTable::Join::Known,
            "passed on, and a repeat is not news");

    // No capacity: the table grows with the entries heard, in blocks that never move; counter sums saturate.
    partial::LvarTable grown(slots);
    std::uint32_t digest = 0;

    for (std::uint32_t owner = 1; owner <= 2000; ++owner) {
        const partial::LvarTable::Entry entry{.owner = owner, .slot = 2, .value = 0x01000000u};
        require(grown.join(entry) == partial::LvarTable::Join::Learned, "every owner's entry is learned");
        digest ^= partial::LvarTable::hash(entry);
    }

    require(grown.size() == 2000 && grown.digest() == digest && grown.entry(1999).owner == 2000,
            "2000 entries, in arrival order, digested");
    require(grown.value(2) == 0xffffffffu, "a sum past u32 saturates");
    require(grown.join({.owner = 1234, .slot = 2, .value = 0x01000000u}) == partial::LvarTable::Join::Known &&
                grown.join({.owner = 1234, .slot = 2, .value = 0x02000000u}) == partial::LvarTable::Join::Learned,
            "each found again through its bucket");

    std::size_t passed = 0;

    while (const auto entry = grown.news()) {
        grown.passed_on(*entry);
        ++passed;
    }

    require(passed == 2000 && !grown.has_news(), "each passed on once");
}

void neighborhood() {
    partial::Neighborhood heard;
    constexpr std::uint32_t lit = 0x10001, speed = 0x10002;
    const std::array one{partial::Neighborhood::Value{lit, 1}, partial::Neighborhood::Value{speed, 40}};
    const std::array two{partial::Neighborhood::Value{lit, 1}, partial::Neighborhood::Value{speed, 70}};
    require(heard.hear(1, 5, one, 0) == partial::Neighborhood::Heard::Newer, "first beacon");
    require(heard.hear(2, 1, two, 100) == partial::Neighborhood::Heard::Newer, "second owner");
    require(heard.aggregate(Observation::NeighborhoodSum, lit, 200) == 2 &&
                heard.aggregate(Observation::NeighborhoodMax, speed, 200) == 70,
            "sum and max over the owners in reach");

    const std::array older{partial::Neighborhood::Value{speed, 99}};
    require(heard.hear(1, 4, older, 300) == partial::Neighborhood::Heard::Older &&
                heard.aggregate(Observation::NeighborhoodMax, speed, 300) == 70,
            "an older beacon is ignored");

    // Owner 1 stays near (same sequence), owner 2 falls silent: 20 s later only owner 1 counts.
    require(heard.hear(1, 5, one, 15'000) == partial::Neighborhood::Heard::Same, "the same beacon refreshes");
    require(heard.aggregate(Observation::NeighborhoodSum, lit, 20'099) == 2, "owner 2 still in reach");
    require(heard.aggregate(Observation::NeighborhoodSum, lit, 20'100) == 1 &&
                heard.aggregate(Observation::NeighborhoodMax, speed, 20'100) == 40,
            "owner 2 expired 20 s after last heard");

    // A newer beacon replaces the owner's values, dropping fields it no longer sends.
    const std::array dark{partial::Neighborhood::Value{speed, 10}};
    require(heard.hear(1, 9, dark, 21'000) == partial::Neighborhood::Heard::Newer &&
                heard.aggregate(Observation::NeighborhoodSum, lit, 21'000) == 0,
            "a newer beacon replaces");

    // Nobody in reach: a max reads the field's declared minimum, a sum reads 0.
    require(heard.aggregate(Observation::NeighborhoodMax, speed, 60'000, 3) == 3 &&
                heard.aggregate(Observation::NeighborhoodSum, speed, 60'000, 3) == 0,
            "nobody in reach: the minimum for a max, 0 for a sum");
    require(heard.aggregate(Observation::NeighborhoodMax, speed, 21'000, 3) == 10, "someone in reach: their max");

    // Full: the value heard longest ago makes room.
    partial::Neighborhood crowded;

    for (std::uint32_t owner = 1; owner <= partial::Neighborhood::capacity; ++owner)
        crowded.hear(owner, 1, std::array{partial::Neighborhood::Value{lit, 1}}, owner);

    crowded.hear(100, 1, std::array{partial::Neighborhood::Value{speed, 5}}, 1000);
    require(crowded.size() == partial::Neighborhood::capacity &&
                crowded.aggregate(Observation::NeighborhoodSum, lit, 1000) == partial::Neighborhood::capacity - 1 &&
                crowded.aggregate(Observation::NeighborhoodMax, speed, 1000) == 5,
            "the oldest heard made room");
}

/// Residents are their owner ids as MACs; state words 0 and 1 of every class are neighborhood fields of class 1, the
/// second declaring a minimum of 3.
struct Setup final : partial::StateCarrier::Directory {
    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        return mac >= 1 && mac <= 8 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(mac)) : std::nullopt;
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t, std::uint8_t index) const override {
        return index < 2 ? std::optional<std::uint32_t>(0x10001u + index) : std::nullopt;
    }

    std::uint32_t neighborhood_min(std::uint32_t code) const override {
        return code == 0x10002u ? 3 : 0;
    }
};

struct Resident {
    std::unique_ptr<partial::StateCarrier> carrier;
    std::uint64_t next_poll = 0;
    std::size_t frames = 0;
};

/// A line of residents, each hearing only its neighbours, polled at 4 frames/s with a fixed share of frames lost.
struct Line {
    Setup setup;
    std::vector<Resident> residents;
    std::mt19937 radio{11};
    double loss;

    Line(std::size_t count, double lost) : loss(lost) {
        for (std::uint32_t owner = 1; owner <= count; ++owner) {
            auto random = [state = std::uint64_t{owner}]() mutable { return state = state * 6364136223846793005u + 1; };
            residents.push_back({.carrier = std::make_unique<partial::StateCarrier>(random, setup, slots)});
            residents.back().carrier->open(4, owner);
        }
    }

    void run(std::uint64_t from, std::uint64_t until) {
        std::uniform_real_distribution<double> chance(0, 1);
        Bytes output(tet::frame_bytes);

        for (auto now = from; now < until; now += 10) {
            for (std::size_t i = 0; i < residents.size(); ++i) {
                auto& resident = residents[i];

                if (now < resident.next_poll)
                    continue;

                resident.next_poll = now + 250;
                const auto sent = resident.carrier->poll(now, output);

                if (!sent)
                    continue;

                require(sent->nearby && sent->bytes <= tet::frame_bytes, "state frames go to neighbours only");
                ++resident.frames;
                const auto frame = std::span(output).first(sent->bytes);

                for (const auto j : {i - 1, i + 1}) {
                    if (j < residents.size() && chance(radio) >= loss)
                        require(residents[j].carrier->receive(i + 1, frame, now), "a state frame is taken");
                }
            }
        }
    }
};

void carrier_line() {
    // Four residents in a line, 20 % of frames lost: each contributes its own counter component; resident 1 raises the
    // flag.
    Line line(4, 0.2);

    for (std::uint32_t owner = 1; owner <= 4; ++owner) {
        auto& carrier = *line.residents[owner - 1].carrier;
        require(carrier.contribute({.owner = owner, .slot = 2, .value = owner * 10}) ==
                    partial::LvarTable::Join::Learned,
                "its own component");
        carrier.beacon(1, std::array{partial::StateFrame::Value{.index = 0, .value = owner}});
    }

    line.residents[0].carrier->contribute({.owner = 0, .slot = 0, .value = 1});
    line.run(0, 30'000);

    const auto digest = line.residents[0].carrier->lvars().digest();

    for (const auto& resident : line.residents) {
        require(resident.carrier->lvars().digest() == digest && resident.carrier->lvars().value(2) == 100 &&
                    resident.carrier->lvars().value(0) == 1,
                "every resident has every component within 30 s over three hops");
    }

    // Resident 2 hears residents 1 and 3 (the beacons' value at state word 0); its own is not counted.
    require(line.residents[1].carrier->neighborhood().aggregate(Observation::NeighborhoodSum, 0x10001, 30'000) == 4,
            "neighbours' beacons, not its own");

    // Once they agree, the line goes quiet: about a beacon every 5 s, far under the 1 frame/s budget.
    for (auto& resident : line.residents)
        resident.frames = 0;

    line.run(30'000, 90'000);

    for (const auto& resident : line.residents)
        require(resident.frames <= 20, "an agreeing resident sends little more than its beacon");

    // A late contribution travels too.
    line.residents[3].carrier->contribute({.owner = 4, .slot = 2, .value = 41});
    line.run(90'000, 110'000);
    require(line.residents[0].carrier->lvars().value(2) == 101, "growth reaches the far end");
}

void carrier_checks() {
    Setup setup;
    auto random = [] { return std::uint64_t{7}; };
    partial::StateCarrier carrier(random, setup, slots);
    carrier.open(4, 2);

    // Nobody in reach: a max reads the field's declared minimum from the setup, a sum reads 0.
    require(carrier.aggregate(Observation::NeighborhoodMax, 0x10002, 0) == 3 &&
                carrier.aggregate(Observation::NeighborhoodMax, 0x10001, 0) == 0 &&
                carrier.aggregate(Observation::NeighborhoodSum, 0x10002, 0) == 0,
            "an empty neighborhood reads the declared minimum for a max");

    // Owner 1's beacon carried by a resident that is not owner 1 is not taken; its LVar entries are.
    partial::StateFrame forged{.run = 4, .owner = 1, .sequence = 3, .digest = 0};
    forged.add(partial::StateFrame::Value{.index = 0, .value = 9});
    forged.add(partial::StateFrame::Component{.owner = 1, .slot = 2, .value = 6});
    require(carrier.receive(3, encode(forged), 0), "a state frame");
    require(carrier.neighborhood().size() == 0 && carrier.lvars().value(2) == 6,
            "a neighborhood value only from its owner's own device; LVar entries from anyone");

    // Another run, an index that is no neighborhood field, and other frame types.
    auto other_run = forged;
    other_run.run = 5;
    other_run.components[0].value = 50;
    require(carrier.receive(1, encode(other_run), 0) && carrier.lvars().value(2) == 6, "another run is ignored");
    auto unknown = forged;
    unknown.values[0].index = 7;
    require(carrier.receive(1, encode(unknown), 0) && carrier.neighborhood().size() == 0,
            "a beacon with a word that is not a neighborhood field is not taken");
    require(carrier.receive(1, encode(forged), 0) && carrier.neighborhood().size() == 1, "from its owner, it is");
    require(carrier.aggregate(Observation::NeighborhoodMax, 0x10001, 0) == 9, "a heard value, not the minimum");
    require(!carrier.receive(1, Bytes{tet::AckFrame::tag, 4, 0}, 0), "not a state frame");

    // A differing digest starts the rotation; hearing this resident's digest back ends it.
    require(carrier.rotating(), "the sender's digest differed");
    partial::StateFrame agreeing{.run = 4, .owner = 1, .sequence = 4, .digest = carrier.lvars().digest()};
    carrier.receive(1, encode(agreeing), 10);
    require(!carrier.rotating(), "equal digests end it");

    // A closed carrier sends nothing and forgets the run.
    carrier.close();
    Bytes output(tet::frame_bytes);
    require(!carrier.poll(100, output) && carrier.lvars().size() == 0, "closed");
}

} // namespace

int main() {
    state_frames();
    message_frames();
    ack_and_fetch_frames();
    lvar_table();
    neighborhood();
    carrier_line();
    carrier_checks();
    std::cout << "partial-root frames, LVar table, neighborhood and state carrier passed\n";
}
