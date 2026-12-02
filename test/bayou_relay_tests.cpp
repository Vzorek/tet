// The relay ring, the relay and device gossip traffic classes, and how HistoryRouter routes carried frames and shares
// its budget with them. Network behaviour through Node is in node_relay_schwi_tests.
#include "bricks/tet/bayou/gossip.hpp"
#include "bricks/tet/bayou/relay.hpp"

#include <iostream>
#include <source_location>
#include <stdexcept>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using Carried = bayou::HistoryRouter::Carried;
using Bytes = std::vector<std::uint8_t>;

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": relay check failed\n";
        std::abort();
    }
}

/// A history datagram addressed to `owner`/`class_id` whose inner record starts with `kind` (0xb0 progress, 0xb1
/// operation), padded to `size` bytes with `fill`.
Bytes datagram(std::uint32_t owner, std::uint32_t class_id, std::uint8_t kind, std::uint8_t fill,
               std::size_t size = 40) {
    Bytes out(size, fill);
    out[9] = kind;
    require(bayou::LinkEnvelope<>::write_header({.owner = owner, .class_id = class_id}, out));
    return out;
}

Bytes carried(Carried direction, const Bytes& inner) {
    Bytes out{static_cast<std::uint8_t>(direction)};
    out.insert(out.end(), inner.begin(), inner.end());
    return out;
}

std::vector<std::uint8_t> fills(const bayou::RelayRing<256>& ring) {
    std::vector<std::uint8_t> out;
    ring.each([&](const auto& entry) { out.push_back(ring.datagram(entry).back()); });
    return out;
}

/// Capacity counts headers and datagrams; the oldest entry goes first; identical datagrams are stored once.
void ring_keeps_newest_within_its_bytes() {
    bayou::RelayRing<256> ring;
    using Push = bayou::RelayRing<256>::Push;

    // 16 header + 40 datagram = 56 bytes: four fit in 256, a fifth drops the oldest.
    for (std::uint8_t fill = 1; fill <= 4; ++fill)
        require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, fill), fill) == Push::Stored);

    require(ring.size() == 4 && ring.used_bytes() == 224 && ring._evicted == 0);
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 5), 5) == Push::Stored);
    require(ring.size() == 4 && ring._evicted == 1 && (fills(ring) == std::vector<std::uint8_t>{2, 3, 4, 5}));

    // A larger entry drops as many of the oldest as it needs.
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 6, 120), 6) == Push::Stored);
    require(ring.used_bytes() <= 256 && (fills(ring) == std::vector<std::uint8_t>{4, 5, 6}));

    // The same datagram the same way is a duplicate; the other way, or for another owner slot, it is not.
    require(ring.push(Carried::Up, 3, datagram(3, 1, 0xb1, 5), 9) == Push::Duplicate);
    require(ring.size() == 3);
    require(ring.push(Carried::Down, 3, datagram(3, 1, 0xb1, 5), 9) == Push::Stored);
    require(ring.push(Carried::Up, 3, Bytes(241, 0xb4), 9) == Push::TooLarge);
    require(ring.push(Carried::Up, 3, {}, 9) == Push::TooLarge);

    require((fills(ring) == std::vector<std::uint8_t>{5, 6, 5}));

    // Removal keeps the order of the rest; a sent entry goes once it reaches its send limit.
    require(ring.erase_if([](const auto& entry) { return entry.direction == Carried::Down; }) == 1);
    require((fills(ring) == std::vector<std::uint8_t>{5, 6}));
    const auto oldest = [&] {
        std::optional<bayou::RelayRing<256>::Entry> out;
        ring.each([&](const auto& entry) { out = out ? out : entry; });
        return *out;
    };
    ring.sent(oldest(), 2);
    require(oldest().sends == 1 && ring.size() == 2);
    ring.sent(oldest(), 2);
    require((fills(ring) == std::vector<std::uint8_t>{6}));
}

/// A relay stores an owner's datagrams while the root is out of its reach and sends them on once it hears the root,
/// each twice; it stores the root's answers only for owners it carried for and that are out of reach.
void relay_stores_until_the_destination_is_in_reach() {
    constexpr std::uint64_t root = 1, owner_board = 7, other_board = 8;
    bayou::Relay relay;
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};
    relay.open(root);

    // Nothing heard of the root yet: the owner's operations are stored, an identical repeat once.
    const auto first = datagram(3, 1, 0xb1, 1), second = datagram(3, 1, 0xb1, 2);
    require(!relay.receive(owner_board, first, 0) && !relay.receive(owner_board, first, 10));
    require(!relay.receive(owner_board, second, 20));
    require(relay.stored() == 2 && relay._stored_up == 2);
    require(!relay.poll(100, out));

    // A newer acknowledgment from the same board replaces the older one.
    relay.receive(owner_board, datagram(3, 1, 0xb0, 1), 30);
    relay.receive(owner_board, datagram(3, 1, 0xb0, 2), 40);
    require(relay.stored() == 3);

    // In the root's reach: each is carried up, oldest first, twice, then dropped.
    relay.heard(root, 1000);
    std::vector<std::uint8_t> sent;

    for (std::uint64_t now = 1000; now < 1010; ++now) {
        if (const auto bytes = relay.poll(now, out)) {
            require(out[0] == static_cast<std::uint8_t>(Carried::Up) && *bytes == 41);
            sent.push_back(out[*bytes - 1]);
        }
    }

    require((sent == std::vector<std::uint8_t>{1, 2, 2, 1, 2, 2}) && relay.stored() == 0);

    // While the root is in reach, an owner's datagram is not stored: Flood forwards it as it is.
    relay.receive(owner_board, datagram(3, 1, 0xb1, 3), 1500);
    require(relay.stored() == 0);

    // The root's datagram for owner 3, out of reach, is kept; for owner 4, never carried for, it is not.
    relay.receive(other_board, datagram(4, 1, 0xb1, 1), 1500);
    relay.receive(root, datagram(3, 1, 0xb0, 7), 7000);
    relay.receive(root, datagram(4, 1, 0xb0, 7), 7000);
    require(relay.stored() == 1 && relay._stored_down == 1);
    require(!relay.poll(7100, out));
    relay.heard(owner_board, 7200);
    require(relay.poll(7300, out) == 41 && out[0] == static_cast<std::uint8_t>(Carried::Down) && out[10] == 0xb0);

    // Stored datagrams expire.
    relay.receive(owner_board, datagram(3, 1, 0xb1, 9), 20'000);
    require(relay.stored() == 2);
    relay.poll(20'000 + 600'001, out);
    require(relay.stored() == 0 && relay._expired == 2);

    // A full ring drops its oldest entries and stays within its bytes.
    for (std::uint8_t i = 0; i < 200; ++i)
        relay.receive(owner_board, datagram(3, 1, 0xb1, i, 120), 700'000 + i);

    require(relay.used_bytes() <= bayou::Relay::ring_bytes && relay.evicted() > 0);
    require(relay.stored() == bayou::Relay::ring_bytes / (16 + 120));
    std::cout << "relay ring: " << relay.stored() << " datagrams of 120 bytes in " << bayou::Relay::ring_bytes
              << " bytes; sizeof(Relay) " << sizeof(bayou::Relay) << ", sizeof(Gossip) " << sizeof(bayou::Gossip)
              << '\n';
}

Bytes gossip_frame(std::uint32_t epoch, std::vector<std::array<std::uint32_t, 3>> entries) {
    Bytes out(bayou::link_datagram_bytes);
    bayou::detail::PacketWriter writer(out);
    require(writer.byte(bayou::Gossip::tag) && writer.number(epoch) &&
            writer.byte(static_cast<std::uint8_t>(entries.size())));

    for (const auto& [owner, committed, revision] : entries)
        require(writer.number(owner) && writer.number(committed) && writer.number(revision));

    out.resize(writer.size());
    return out;
}

/// Gossip joins frontiers by maximum, passes them on, and keeps frames within one datagram.
void gossip_joins_and_passes_on_frontiers() {
    std::uint64_t seed = 1;
    const auto random = [&] { return seed = seed * 6364136223846793005ULL + 1442695040888963407ULL; };
    bayou::Gossip a(random), b(random);
    a.open({.epoch = 9});
    b.open({.epoch = 9});
    std::array<std::uint8_t, bayou::link_datagram_bytes> out{};

    require(a.receive(0, gossip_frame(9, {{5, 10, 12}, {6, 1, 2}}), 0));
    require(a.receive(0, gossip_frame(9, {{5, 4, 20}}), 0));
    require((a.frontier(5) == bayou::Gossip::Frontier{.committed = 10, .revision = 20}));
    require(!a.frontier(7));

    // Frames of another run, malformed ones and foreign tags change nothing; a foreign tag is not consumed.
    require(a.receive(0, gossip_frame(8, {{7, 1, 1}}), 0) && !a.frontier(7));
    auto truncated = gossip_frame(9, {{7, 1, 1}});
    truncated.pop_back();
    require(a.receive(0, truncated, 0) && !a.frontier(7));
    require(!a.receive(0, Bytes{0xb4, 1, 2}, 0));

    // A passes on what it learned to B, which never heard the original frame.
    std::optional<std::size_t> bytes;

    for (std::uint64_t now = 0; now < 3000 && !bytes; now += 20)
        bytes = a.poll(now, out);

    require(bytes && b.receive(0, std::span(out).first(*bytes), 3000));
    require((b.frontier(5) == bayou::Gossip::Frontier{.committed = 10, .revision = 20}));
    require((b.frontier(6) == bayou::Gossip::Frontier{.committed = 1, .revision = 2}));

    // Many owners: every frame fits one datagram and carries at most eleven entries; capacity is 32 owners.
    for (std::uint32_t owner = 100; owner < 140; owner += 4) {
        std::vector<std::array<std::uint32_t, 3>> entries;

        for (std::uint32_t i = 0; i < 4; ++i)
            entries.push_back({owner + i, 0xffffffffu, 0xffffffffu});

        a.receive(0, gossip_frame(9, entries), 4000);
    }

    require(a.frontier(129) && !a.frontier(130));
    std::size_t frames = 0;

    for (std::uint64_t now = 4000; now < 200'000; now += 20) {
        if (const auto size = a.poll(now, out)) {
            require(*size <= bayou::link_datagram_bytes && out[0] == bayou::Gossip::tag && out[2] <= 11);
            ++frames;
        }
    }

    // A board that hears nobody says hello every 4 s, after the first intervals of 1 to 16 s.
    require(frames > 0 && frames <= 56);
}

/// Stands in for an owner history in router tests.
class FakeHistory final : public bayou::OwnerSession {
  public:
    std::vector<std::uint32_t> senders;
    unsigned pending = 0;
    bool streaming = false;

    bayou::Result submit(const bayou::SessionGame::Payload&, bayou::TimePoint, std::uint32_t) override {
        return bayou::Result::Invalid;
    }

    bool input(const std::string&, bayou::TimePoint, bayou::BoardTime) override {
        return false;
    }

    std::optional<bayou::Result> fire(bayou::TimePoint, std::uint32_t) override {
        return std::nullopt;
    }

    void maintain(bayou::TimePoint) override {}

    bool receive(std::uint32_t sender, bayou::TimePoint, std::span<const std::uint8_t>) override {
        senders.push_back(sender);
        return true;
    }

    std::optional<bayou::LinkDatagram> poll(bayou::TimePoint, std::span<std::uint8_t> output) override {
        if (!pending)
            return std::nullopt;

        --pending;
        output[0] = 0xb4;
        return bayou::LinkDatagram{.peer = 0, .bytes = 1};
    }

    void stream(bool on) override {
        streaming = on;
    }

    std::optional<std::string> render(bool, bayou::BoardTime) override {
        return std::nullopt;
    }

    bayou::WriteResult checkpoint() override {
        return bayou::WriteResult::Accepted;
    }

    const bayou::SessionReplica& replica() const override {
        throw std::logic_error("not used");
    }

    bayou::TimePoint recovered_time() const override {
        return 0;
    }
};

/// Always has a frame of one tag.
class Busy final : public bayou::HistoryRouter::Traffic {
  public:
    bool receive(std::uint64_t, std::span<const std::uint8_t>, std::uint64_t) override {
        return false;
    }

    std::optional<std::size_t> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        output[0] = 0xb9;
        return 1;
    }
};

/// The root takes a carried-up datagram as if from its owner, a board a carried-down one as if from the root; a
/// history and the traffic classes take turns, and a history streams while its peer is out of reach.
void router_routes_carried_frames_and_alternates() {
    const auto now = [] { return bayou::TimePoint{5}; };
    const auto history = datagram(3, 2, 0xb1, 1);

    bayou::HistoryRouter root(1, true);
    root.open(1, true);
    auto& at_root = static_cast<FakeHistory&>(
        root.add({.mac = 7, .id = 3, .class_id = 2, .history = std::make_unique<FakeHistory>()}));
    require(root.receive(99, carried(Carried::Up, history), 0, now) &&
            at_root.senders == std::vector<std::uint32_t>{3});
    require(root.receive(99, history, 0, now) && at_root.senders.size() == 1);
    require(!root.receive(99, carried(Carried::Down, history), 0, now));
    require(!root.receive(99, carried(Carried::Up, datagram(4, 2, 0xb1, 1)), 0, now));
    require(root.receive(7, history, 0, now) && at_root.senders.size() == 2);

    bayou::HistoryRouter board(7, false);
    std::vector<std::uint8_t> sent;
    board.send = [&](const auto& bytes) { sent.push_back(bytes.at(0)); };
    board.open(1, true);
    auto& own = static_cast<FakeHistory&>(
        board.add({.mac = 7, .id = 3, .class_id = 2, .history = std::make_unique<FakeHistory>()}));
    require(board.receive(99, carried(Carried::Down, history), 0, now) && own.senders == std::vector<std::uint32_t>{1});
    require(!board.receive(99, carried(Carried::Up, history), 0, now));

    Busy busy;
    board.attach(busy);
    own.pending = 3;

    for (std::uint64_t local_ms = 0; local_ms < 8000; local_ms += 1000)
        board.poll(local_ms, now);

    require((sent == std::vector<std::uint8_t>{0xb4, 0xb9, 0xb4, 0xb9, 0xb4, 0xb9, 0xb9, 0xb9}));
    require(own.streaming);
    board.heard(1, 8000);
    own.pending = 1;
    board.poll(8000, now);
    require(!own.streaming);
    board.poll(13'500, now);
    board.poll(14'500, now);
    require(own.streaming);
}

} // namespace

int main() {
    ring_keeps_newest_within_its_bytes();
    relay_stores_until_the_destination_is_in_reach();
    gossip_joins_and_passes_on_frontiers();
    router_routes_carried_frames_and_alternates();
    std::cout << "relay ring, relay, gossip and carried routing passed\n";
}
