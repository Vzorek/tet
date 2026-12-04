// Publication frames, the fixed publication tables, and the publication traffic class between residents without a
// history: acceptance rules, neighbourhood expiry, passing global values and environment components on, refresh and
// capacity. Publishing a device's own history's values through Node is in node_publication_schwi_tests.
#include "bricks/tet/bayou/publication_traffic.hpp"

#include <iostream>
#include <random>
#include <source_location>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using Frame = bayou::PublicationFrame;
using Kind = Frame::Kind;
using Traffic = bayou::PublicationTraffic;
using Bytes = std::vector<std::uint8_t>;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": publication check failed\n";
        std::abort();
    }
}

constexpr std::uint32_t epoch = 9;
constexpr std::uint32_t player_class = 2;
constexpr std::uint32_t root_class = 1;
constexpr std::uint32_t environment_code = root_class * 65536 + 1;

constexpr std::uint32_t code(std::uint32_t field) {
    return player_class * 65536 + field;
}

Bytes encode(const Frame& frame) {
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    const auto size = frame.encode(out);
    require(size.has_value());
    return {out.begin(), out.begin() + static_cast<std::ptrdiff_t>(*size)};
}

Frame frame(Kind kind, std::uint32_t owner, std::uint32_t revision, std::initializer_list<Frame::Entry> entries) {
    Frame out{.kind = kind, .epoch = epoch, .owner = owner, .revision = revision};

    for (const auto& entry : entries)
        out.entries[out.count++] = entry;

    return out;
}

/// Owners 2 to 5 on residents with MACs 102 to 105, playing the player class; the environment field starts at 10.
Traffic::Run run(std::uint32_t player = player_class) {
    Traffic::Run out{.epoch = epoch};

    for (std::uint32_t owner = 2; owner <= 5; ++owner)
        out.roster.push_back({.owner = owner, .mac = 100 + owner, .class_id = player});

    out.environment.push_back({.key = environment_code, .value = 10});
    return out;
}

std::optional<Bytes> poll(Traffic& traffic, std::uint64_t now) {
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    const auto size = traffic.poll(now, out);

    if (!size)
        return std::nullopt;

    return Bytes(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(*size));
}

void frames_round_trip_and_reject_malformed_bytes() {
    const auto global = frame(Kind::Global, 3, 41, {{code(1), 7}, {code(4), 0xffffffff}});
    const auto bytes = encode(global);
    require(bytes.size() == 6 + (3 + 1) + (3 + 5)); // Header, then two codes and values.
    const auto decoded = Frame::decode(bytes);
    require(decoded && decoded->kind == Kind::Global && decoded->owner == 3 && decoded->revision == 41);
    require(decoded->count == 2 && decoded->values()[1] == Frame::Entry{.code = code(4), .value = 0xffffffff});

    // The largest frame fits one datagram.
    Frame full{.kind = Kind::Global, .epoch = 0xffffffff, .owner = 0xffffffff, .revision = 0xffffffff};

    for (std::uint32_t i = 0; i < Frame::max_entries; ++i)
        full.entries[full.count++] = {.code = 0xfffffff0 + i, .value = 0xffffffff};

    require(encode(full).size() == Frame::header_bytes + Frame::max_entries * Frame::entry_bytes);
    require(encode(full).size() <= bayou::link_datagram_bytes);

    // Out of order or repeated codes, an empty frame, a revision on an environment frame, trailing bytes, another tag.
    auto unordered = global;
    std::swap(unordered.entries[0], unordered.entries[1]);
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    require(!unordered.encode(out));
    require(!frame(Kind::Global, 3, 1, {}).encode(out));
    require(!frame(Kind::Environment, 3, 1, {{environment_code, 1}}).encode(out));
    auto trailing = bytes;
    trailing.push_back(0);
    require(!Frame::decode(trailing));
    auto other = bytes;
    other[0] = 0xbb;
    require(!Frame::decode(other));
    auto kind = bytes;
    kind[1] = 4;
    require(!Frame::decode(kind));
    auto truncated = bytes;
    truncated.pop_back();
    require(!Frame::decode(truncated));
}

void tables_join_by_revision_then_value() {
    bayou::PublicationTable<2> table;
    using Merge = bayou::PublicationTable<2>::Merge;
    require(table.merge(2, code(1), 5, 10, 0) == Merge::Learned);
    require(table.merge(2, code(1), 9, 9, 0) == Merge::Behind);
    require(table.merge(2, code(1), 5, 10, 0) == Merge::Same);
    // A newer revision wins even with a smaller value: a reconciled global value may decrease.
    require(table.merge(2, code(1), 3, 11, 0) == Merge::Learned);
    require(table.find(2, code(1), 0)->value == 3);
    require(table.merge(3, code(1), 1, 1, 0) == Merge::Learned);
    require(table.merge(4, code(1), 1, 1, 0) == Merge::Refused);

    // Every order of the same frames ends in the same table.
    std::vector<std::array<std::uint32_t, 2>> updates{{1, 4}, {2, 8}, {3, 6}, {3, 6}, {5, 2}, {4, 9}};
    std::mt19937 random(5);

    for (int round = 0; round < 20; ++round) {
        std::shuffle(updates.begin(), updates.end(), random);
        bayou::PublicationTable<1> shuffled;

        for (const auto& [revision, value] : updates)
            shuffled.merge(2, code(1), value, revision, 0);

        require(shuffled.find(2, code(1), 0)->revision == 5 && shuffled.find(2, code(1), 0)->value == 2);
    }

    // An evicting table forgets entries not heard for its limit and makes room by dropping the oldest.
    bayou::PublicationTable<2> nearby(1000);
    require(nearby.merge(2, code(1), 1, 1, 0) == Merge::Learned);
    require(nearby.merge(3, code(1), 1, 1, 500) == Merge::Learned);
    require(nearby.find(2, code(1), 1000) && !nearby.find(2, code(1), 1001));
    require(nearby.merge(4, code(1), 1, 1, 900) == Merge::Learned);
    require(!nearby.find(2, code(1), 900) && nearby.find(3, code(1), 900) && nearby.find(4, code(1), 900));
    require(nearby.size(900) == 2 && nearby.size(2000) == 0);
}

void neighborhood_comes_from_its_owner_and_expires() {
    Traffic traffic;
    traffic.open(run());
    const auto advertisement = encode(frame(Kind::Neighborhood, 3, 5, {{code(2), 1}}));

    // Only owner 3's own resident (MAC 103) may advertise its neighborhood.
    require(traffic.receive(104, advertisement, 1000));
    require(!traffic.neighborhood(3, code(2), 1000) && traffic._rejected == 1);
    require(traffic.receive(103, advertisement, 1000));
    require(traffic.neighborhood(3, code(2), 1000) == Traffic::Value{.value = 1, .revision = 5});

    // Another run, an unknown owner and a field of another class are ignored.
    auto other_run = frame(Kind::Neighborhood, 3, 6, {{code(2), 2}});
    other_run.epoch = epoch + 1;
    require(traffic.receive(103, encode(other_run), 1500));
    require(traffic.receive(109, encode(frame(Kind::Neighborhood, 9, 1, {{code(2), 2}})), 1500));
    require(traffic.receive(103, encode(frame(Kind::Neighborhood, 3, 6, {{root_class * 65536 + 2, 2}})), 1500));
    require(traffic.neighborhood(3, code(2), 1500)->value == 1 && traffic._rejected == 3);

    // Repeating it keeps it in reach; silence for longer than the expiry forgets it. Nothing is passed on.
    require(traffic.receive(103, advertisement, 1000 + Traffic::expiry_ms));
    require(traffic.neighborhood(3, code(2), 1000 + 2 * Traffic::expiry_ms).has_value());
    require(!traffic.neighborhood(3, code(2), 1001 + 2 * Traffic::expiry_ms));
    require(!poll(traffic, 2000 + 2 * Traffic::expiry_ms));

    // Frames of other traffic classes are not consumed.
    require(!traffic.receive(103, Bytes{0xbb, 1}, 3000));
}

/// A line of residents that hear only their neighbours, without histories of their own: each passes global values and
/// environment components on to the next.
void global_values_cross_several_hops() {
    std::array<Traffic, 4> line;

    for (auto& traffic : line)
        traffic.open(run());

    const auto send = [&](std::size_t from, const Bytes& bytes, std::uint64_t now) {
        for (const auto to : {from - 1, from + 1}) {
            if (to < line.size())
                line[to].receive(200 + from, bytes, now);
        }
    };

    // Resident 0 hears owner 4's global frame and its environment component, out of order with an older one.
    line[0].receive(104, encode(frame(Kind::Global, 4, 8, {{code(1), 30}, {code(3), 2}})), 0);
    line[0].receive(104, encode(frame(Kind::Global, 4, 7, {{code(1), 50}})), 0);
    line[0].receive(104, encode(frame(Kind::Environment, 4, 0, {{environment_code, 6}})), 0);
    line[0].receive(104, encode(frame(Kind::Environment, 4, 0, {{environment_code, 4}})), 0);

    std::uint64_t now = 0;

    for (int step = 0; step < 12; ++step, now += 1000) {
        for (std::size_t resident = 0; resident < line.size(); ++resident) {
            if (const auto bytes = poll(line[resident], now))
                send(resident, *bytes, now);
        }
    }

    for (const auto& traffic : line) {
        require(traffic.global(4, code(1)) == Traffic::Value{.value = 30, .revision = 8});
        require(traffic.global(4, code(3)) == Traffic::Value{.value = 2, .revision = 8});
        require(traffic.component(4, environment_code) == 6u);
        // Without a class this resident cannot tell a Flag from a GCounter, so it reads no environment value.
        require(!traffic.environment(environment_code));
    }

    // Each resident passed each value on once: one global and one environment frame, then nothing until a refresh.
    require(line[3]._forwarded == 2 && line[1]._forwarded == 2);
    const auto before = line[1]._forwarded;
    require(!poll(line[1], now));

    // A refresh repeats stored values, but only those no neighbour has repeated lately.
    now += Traffic::refresh_ms;
    require(poll(line[1], now).has_value() && line[1]._forwarded == before + 1);
}

/**
 * A neighbour with an older value is answered. One with the same value does not cancel passing news on, as it may not
 * reach everyone this resident reaches, but it postpones this resident's refresh of that value.
 */
void older_neighbours_are_answered_and_equal_ones_postpone_refresh() {
    Traffic a, b;
    a.open(run());
    b.open(run());
    a.receive(102, encode(frame(Kind::Global, 2, 4, {{code(1), 9}})), 0);
    b.receive(102, encode(frame(Kind::Global, 2, 4, {{code(1), 9}})), 0);
    const auto first = poll(a, 0);
    require(first.has_value());
    b.receive(201, *first, 0);
    require(poll(b, 0) == first && !poll(b, 0));

    // b hears a neighbour with revision 3: it answers with 4.
    b.receive(203, encode(frame(Kind::Global, 2, 3, {{code(1), 1}})), 10);
    const auto answer = poll(b, 10);
    require(answer && Frame::decode(*answer)->revision == 4);

    // A refresh is due 15 s after b last sent or heard the value; hearing it again postpones it.
    require(!poll(b, 10 + Traffic::refresh_ms - 1));
    b.receive(201, *first, 10 + Traffic::refresh_ms - 1);
    require(!poll(b, 10 + Traffic::refresh_ms + 5000));
    require(poll(b, 10 + 2 * Traffic::refresh_ms + 5000).has_value());
}

void environment_joins_components_by_maximum() {
    Traffic traffic;
    traffic.open(run());

    // Unknown environment codes are rejected; components of each history join by maximum.
    traffic.receive(1, encode(frame(Kind::Environment, 2, 0, {{environment_code + 1, 5}})), 0);
    require(traffic._rejected == 1);
    traffic.receive(1, encode(frame(Kind::Environment, 2, 0, {{environment_code, 5}})), 0);
    traffic.receive(1, encode(frame(Kind::Environment, 2, 0, {{environment_code, 3}})), 0);
    traffic.receive(1, encode(frame(Kind::Environment, 3, 0, {{environment_code, 1}})), 0);
    require(traffic.component(2, environment_code) == 5u && traffic.component(3, environment_code) == 1u);
}

void tables_refuse_past_capacity() {
    Traffic traffic;
    auto many = run();

    for (std::uint32_t owner = 6; owner < 6 + Traffic::global_slots; ++owner)
        many.roster.push_back({.owner = owner, .mac = 1000 + owner, .class_id = player_class});

    traffic.open(std::move(many));

    for (std::uint32_t owner = 2; owner < 2 + Traffic::global_slots; ++owner)
        traffic.receive(1, encode(frame(Kind::Global, owner, 1, {{code(1), owner}})), 0);

    require(traffic._refused == 0);
    traffic.receive(1, encode(frame(Kind::Global, 2 + Traffic::global_slots, 1, {{code(1), 1}})), 0);
    require(traffic._refused == 1 && !traffic.global(2 + Traffic::global_slots, code(1)));
    require(traffic.global(2, code(1))->value == 2);
}

} // namespace

int main() {
    frames_round_trip_and_reject_malformed_bytes();
    tables_join_by_revision_then_value();
    neighborhood_comes_from_its_owner_and_expires();
    global_values_cross_several_hops();
    older_neighbours_are_answered_and_equal_ones_postpone_refresh();
    environment_joins_components_by_maximum();
    tables_refuse_past_capacity();
    std::cout << "sizeof(PublicationTraffic) = " << sizeof(Traffic) << " bytes\n";
    std::cout << "Publication traffic tests passed\n";
}
