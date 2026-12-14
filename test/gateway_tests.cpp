// The lines between a board and the full root on a computer (bricks/tet/radio/gateway.hpp; docs/console.md#the-gateway):
// base64, a message heard and one to send each way, and the board's room for the computer's messages, which the
// computer counts down from its answers. The root's identity, the board's MAC with the locally administered bit flipped;
// and a board that also plays: the root's messages reach its device over the line, and its device's reach the root.
#include "bricks/tet/radio/gateway.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace gateway = bricks::tet::gateway;
namespace mesh = bricks::disnet::mesh;

/// A message with only its payload.
mesh::Received message(const std::vector<std::uint8_t>& payload) {
    mesh::Received out{};
    out.payload = payload;
    return out;
}

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

mesh::StationId station(std::uint8_t last) {
    mesh::StationId out;
    out.data()[0] = 2;
    out.data()[5] = last;
    return out;
}

/// A mesh that takes a message only while it has room.
struct Network {
    std::size_t room = 0;
    std::vector<std::uint8_t> priorities;

    bool writable(std::uint8_t) const {
        return room > 0;
    }

    mesh::SendResult send(const mesh::SendOptions& options, std::span<const std::uint8_t>) {
        require(room > 0, "sent only while writable");
        --room;
        priorities.push_back(options.priority);
        return mesh::SendResult::Queued;
    }
};

void base64() {
    for (std::size_t size = 0; size < 8; ++size) {
        std::vector<std::uint8_t> bytes;

        for (std::size_t i = 0; i < size; ++i)
            bytes.push_back(static_cast<std::uint8_t>(0xf0 + i * 7));

        require(gateway::unbase64(gateway::base64(bytes)) == bytes, "base64 round trip");
    }

    require(gateway::base64(std::vector<std::uint8_t>{'M', 'a'}) == "TWE=", "padding");
    require(!gateway::unbase64("TWE"), "a length not of four");
    require(!gateway::unbase64("T=WE"), "padding inside");
    require(!gateway::unbase64("TW!E"), "a letter not of base64");
}

void records() {
    // One target and the largest payload: the longest record.
    const std::vector<std::uint8_t> payload(mesh::payload_bytes, 0xab);
    const std::vector<std::uint8_t> one{2, 0, 0, 0, 0, 8};
    const mesh::Received heard{.id = {.origin = station(7), .boot = 0x1234, .sequence = 0x89abcdef},
                               .targets = {one},
                               .kind = mesh::Kind::Root,
                               .ttl = 9,
                               .priority = 5,
                               .received_at_ms = 99,
                               .rssi = std::int8_t{-71},
                               .payload = payload};
    const auto line = gateway::encode_heard(heard);
    require(line.size() <= gateway::line_bytes, "the longest message fits a line");
    const auto back = gateway::decode_heard(std::string_view(line).substr(7));
    require(back && back->id == heard.id && back->targets == one && back->kind == heard.kind &&
                back->ttl == 9 && back->priority == 5 && back->rssi == std::int8_t{-71} &&
                back->payload == payload,
            "a message heard comes back whole");
    require(back->received(1234).received_at_ms == 1234, "on the computer's clock");

    const std::vector<std::uint8_t> none;
    const mesh::Received everyone{.id = heard.id, .targets = {none}, .kind = mesh::Kind::Flood, .ttl = 2, .priority = 0,
                                  .received_at_ms = 1, .rssi = {}, .payload = payload};
    const auto everyone_back = gateway::decode_heard(std::string_view(gateway::encode_heard(everyone)).substr(7));
    require(everyone_back && everyone_back->targets.empty() && everyone_back->payload == payload,
            "a message for everyone names no target");

    const std::array<mesh::StationId, 2> two{station(3), station(4)};
    const auto sent = gateway::encode_send({.kind = mesh::Kind::Flood, .ttl = 10, .targets = two, .priority = 4},
                                          std::vector<std::uint8_t>{1, 2, 3});
    const auto send = gateway::decode_send(std::string_view(sent).substr(3));
    require(send && send->kind == mesh::Kind::Flood && send->ttl == 10 &&
                send->targets == std::vector<mesh::StationId>{station(3), station(4)} && send->priority == 4 &&
                send->payload == std::vector<std::uint8_t>{1, 2, 3},
            "a message to send comes back whole, with its targets");
    require(!gateway::decode_send(gateway::base64(std::vector<std::uint8_t>{3, 1, 0, 0, 1})),
            "an unknown kind is refused");
}

void flow() {
    Network network;
    std::vector<std::string> to_computer;
    gateway::Board<Network> board(network, [&](std::string_view line) { to_computer.emplace_back(line); });
    const auto root = gateway::station(gateway::root_identity(0x020000000009));
    std::vector<std::string> to_board;
    gateway::Computer computer([&](std::string_view line) {
        to_board.emplace_back(line);
        return true;
    });
    std::vector<std::uint8_t> delivered;
    computer.deliver = [&](const gateway::Heard& heard, std::uint64_t) { delivered.push_back(heard.payload[0]); };
    std::uint64_t now = 1000;
    const auto carry = [&] {
        for (const auto& line : std::exchange(to_board, {}))
            require(board.command(line, now, {.mac = 0x020000000009, .type = "semaphore", .air = {.frames = 3, .bytes = 4}}),
                    "every line of the computer is the gateway's");

        board.poll(now);

        for (const auto& line : std::exchange(to_computer, {}))
            computer.feed(line + "\n", now);

        computer.poll(now);
        now += 20;
    };

    require(!computer.writable(0), "before the board answers, nothing is sent");
    board.heard(message({9}), root);
    require(to_computer.empty(), "the board says nothing until the computer spoke");
    computer.poll(now);
    carry();
    require(computer.up() && computer.board()->mac == 0x020000000009 && computer.board()->type == "semaphore" &&
                computer.air().frames == 3 && !computer.board()->plays,
            "the board's answer brings the radio up");

    // The mesh is full: the board holds 8, and the computer sends no more than that.
    std::size_t sent = 0;
    for (std::uint8_t i = 0; computer.writable(0); ++i, ++sent)
        computer.send({.priority = static_cast<std::uint8_t>(i % 3)}, std::vector<std::uint8_t>{i});

    require(sent == gateway::queue_frames, "the computer sends what the board has room for");
    carry();
    require(board.free() == 0 && !computer.writable(0), "the board is full, and the computer knows");

    network.room = 3;
    carry();
    require(network.priorities == std::vector<std::uint8_t>{0, 0, 0}, "the most urgent go first");
    for (int i = 0; i < 30 && !computer.writable(0); ++i)
        carry();

    require(computer.writable(0), "room again once the board says so at the next heartbeat");

    board.heard(message({7}), root);
    carry();
    require(delivered == std::vector<std::uint8_t>{7}, "what the board hears reaches the root");

    // A message the mesh delivered for the board's own device alone is not the root's.
    const std::vector<std::uint8_t> to_board_only{2, 0, 0, 0, 0, 9};
    auto mine = message({6});
    mine.targets = {to_board_only};
    board.heard(mine, root);
    carry();
    require(delivered == std::vector<std::uint8_t>{7}, "a message for another target does not reach the root");

    // The board stops answering: the radio is lost after `silent_ms`.
    for (std::uint64_t end = now + gateway::silent_ms + gateway::heartbeat_ms + 40; now < end; now += 20)
        computer.poll(now);

    require(!computer.up() && !computer.writable(0), "a board that does not answer is lost");
    board.poll(now);
    require(!board.computer(), "and the board knows the computer is gone");
}

void identity() {
    static_assert(gateway::root_identity(0x24'0a'c4'12'34'56) == 0x26'0a'c4'12'34'56, "a maker's MAC gets the bit set");
    static_assert(gateway::root_identity(0x26'0a'c4'12'34'56) == 0x24'0a'c4'12'34'56, "one that has it, cleared");
    static_assert(gateway::root_identity(gateway::root_identity(0x30'ae'a4'00'00'01)) == 0x30'ae'a4'00'00'01,
                  "flipped twice, the board's MAC");
    require(gateway::station(0x24'0a'c4'12'34'56).data()[0] == 0x24 &&
                gateway::station(0x24'0a'c4'12'34'56).data()[5] == 0x56,
            "a station ID is the MAC's bytes, the first most significant");
}

/// A board that also plays: the computer's messages go to the air and to the device it plays, and that device's go to
/// the air and to the computer, each heard as if next to its sender.
void playing() {
    Network network;
    network.room = 100;
    std::vector<std::string> to_computer;
    gateway::Board<Network> board(network, [&](std::string_view line) { to_computer.emplace_back(line); });
    constexpr std::uint64_t mac = 0x240ac4123456;
    std::vector<mesh::Received> played;
    std::vector<std::vector<std::uint8_t>> played_payloads;
    board.play(mac, gateway::root_identity(mac), [&](const mesh::Received& message) {
        played.push_back(message);
        played_payloads.emplace_back(message.payload.begin(), message.payload.end());
    });
    require(board.plays(), "it plays");

    std::vector<std::string> to_board;
    gateway::Computer computer([&](std::string_view line) {
        to_board.emplace_back(line);
        return true;
    });
    std::vector<gateway::Heard> delivered;
    computer.deliver = [&](const gateway::Heard& heard, std::uint64_t) { delivered.push_back(heard); };
    std::uint64_t now = 1000;
    const auto carry = [&] {
        for (const auto& line : std::exchange(to_board, {}))
            require(board.command(line, now, {.mac = mac, .type = "semaphore"}), "the computer's line");

        board.poll(now);

        for (const auto& line : std::exchange(to_computer, {}))
            computer.feed(line + "\n", now);

        computer.poll(now);
        now += 20;
    };

    // Before the computer spoke, the device's own messages go to the air alone.
    board.own({.kind = mesh::Kind::Flood, .ttl = 3}, std::vector<std::uint8_t>{1}, now);
    require(to_computer.empty(), "nothing for a computer that is not there");
    computer.poll(now);
    carry();
    require(computer.up() && computer.board()->plays, "the heartbeat says the board plays");

    computer.send({.kind = mesh::Kind::Flood, .ttl = 4, .priority = 2}, std::vector<std::uint8_t>{5, 6});
    carry();
    require(network.priorities == std::vector<std::uint8_t>{2}, "the root's message goes to the air");
    require(played.size() == 1 && played[0].id.origin == gateway::station(gateway::root_identity(mac)) &&
                played[0].rssi == gateway::local_rssi && played[0].kind == mesh::Kind::Flood &&
                played_payloads[0] == std::vector<std::uint8_t>{5, 6} && played[0].received_at_ms == now - 20,
            "and to the device the board plays, from the root, next to it");

    board.own({.kind = mesh::Kind::Neighborhood, .priority = 4}, std::vector<std::uint8_t>{7}, now);
    carry();
    require(delivered.size() == 1 && delivered[0].id.origin == gateway::station(mac) &&
                delivered[0].rssi == gateway::local_rssi && delivered[0].kind == mesh::Kind::Neighborhood &&
                delivered[0].payload == std::vector<std::uint8_t>{7},
            "the device's own message reaches the root, from the board's MAC, next to it");

    board.heard(message({9}), gateway::station(gateway::root_identity(mac)));
    carry();
    require(delivered.size() == 2 && delivered[1].payload == std::vector<std::uint8_t>{9} && played.size() == 1,
            "what the mesh delivers goes to the computer; the firmware hands it to its device itself");

    // Isolated (`isolate 1`), the line is cut both ways, as the radio is.
    bool isolated = true;
    board.play(mac, gateway::root_identity(mac), [&](const mesh::Received& message) {
        played.push_back(message);
        played_payloads.emplace_back(message.payload.begin(), message.payload.end());
    }, [&] { return isolated; });
    computer.send({.kind = mesh::Kind::Flood, .ttl = 4}, std::vector<std::uint8_t>{8});
    board.own({.kind = mesh::Kind::Flood, .ttl = 3}, std::vector<std::uint8_t>{10}, now);
    carry();
    require(played.size() == 1 && delivered.size() == 2, "isolated, neither reaches the other over the line");

    isolated = false;
    computer.send({.kind = mesh::Kind::Flood, .ttl = 4}, std::vector<std::uint8_t>{11});
    board.own({.kind = mesh::Kind::Flood, .ttl = 3}, std::vector<std::uint8_t>{12}, now);
    carry();
    require(played.size() == 2 && played_payloads[1] == std::vector<std::uint8_t>{11} && delivered.size() == 3 &&
                delivered[2].payload == std::vector<std::uint8_t>{12},
            "and again once it is not");

    // Targets: the root's message for another device does not reach the one the board plays, and that device's message
    // for another does not reach the root; each reaches the other when it names it.
    const std::array<mesh::StationId, 1> other{gateway::station(0x020000000077)};
    const std::array<mesh::StationId, 1> player{gateway::station(mac)};
    const std::array<mesh::StationId, 1> root{gateway::station(gateway::root_identity(mac))};
    computer.send({.kind = mesh::Kind::Neighborhood, .targets = other}, std::vector<std::uint8_t>{13});
    board.own({.kind = mesh::Kind::Neighborhood, .targets = other}, std::vector<std::uint8_t>{14}, now);
    carry();
    require(played.size() == 2 && delivered.size() == 3, "a message for another crosses the line neither way");

    computer.send({.kind = mesh::Kind::Neighborhood, .targets = player}, std::vector<std::uint8_t>{15});
    board.own({.kind = mesh::Kind::Neighborhood, .targets = root}, std::vector<std::uint8_t>{16}, now);
    carry();
    require(played.size() == 3 && played_payloads[2] == std::vector<std::uint8_t>{15} && delivered.size() == 4 &&
                delivered[3].payload == std::vector<std::uint8_t>{16} && delivered[3].targets.size() == 6,
            "one for the other side crosses it");
}

} // namespace

int main() {
    base64();
    records();
    flow();
    identity();
    playing();
    std::cout << "gateway: base64, records, flow, identity and playing\n";
    return 0;
}
