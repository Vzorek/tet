// The lines between a board and the full root on a computer (bricks/tet/radio/gateway.hpp; docs/console.md#the-gateway):
// base64, a message heard and one to send each way, and the board's room for the computer's messages, which the
// computer counts down from its answers.
#include "bricks/tet/radio/gateway.hpp"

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
    const std::vector<std::uint8_t> payload(mesh::payload_bytes, 0xab);
    const mesh::Received heard{.id = {.origin = station(7), .boot = 0x1234, .sequence = 0x89abcdef},
                               .target = mesh::broadcast(),
                               .kind = mesh::Kind::Root,
                               .ttl = 9,
                               .hops = 2,
                               .priority = 5,
                               .received_at_ms = 99,
                               .rssi = std::int8_t{-71},
                               .payload = payload};
    const auto line = gateway::encode_heard(heard);
    require(line.size() <= gateway::line_bytes, "the longest message fits a line");
    const auto back = gateway::decode_heard(std::string_view(line).substr(7));
    require(back && back->id == heard.id && back->target == heard.target && back->kind == heard.kind &&
                back->ttl == 9 && back->hops == 2 && back->priority == 5 && back->rssi == std::int8_t{-71} &&
                back->payload == payload,
            "a message heard comes back whole");
    require(back->received(1234).received_at_ms == 1234, "on the computer's clock");

    const auto sent = gateway::encode_send({.kind = mesh::Kind::Flood, .ttl = 10, .target = station(3), .priority = 4},
                                          std::vector<std::uint8_t>{1, 2, 3});
    const auto send = gateway::decode_send(std::string_view(sent).substr(3));
    require(send && send->options.kind == mesh::Kind::Flood && send->options.ttl == 10 &&
                send->options.target == station(3) && send->options.priority == 4 &&
                send->payload == std::vector<std::uint8_t>{1, 2, 3},
            "a message to send comes back whole");
    require(!gateway::decode_send(gateway::base64(std::vector<std::uint8_t>{3, 1, 0, 0, 0, 0, 0, 0, 0, 1})),
            "an unknown kind is refused");
}

void flow() {
    Network network;
    std::vector<std::string> to_computer;
    gateway::Board<Network> board(network, [&](std::string_view line) { to_computer.emplace_back(line); });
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
    board.heard(message({9}));
    require(to_computer.empty(), "the board says nothing until the computer spoke");
    computer.poll(now);
    carry();
    require(computer.up() && computer.board()->mac == 0x020000000009 && computer.board()->type == "semaphore" &&
                computer.air().frames == 3,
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

    board.heard(message({7}));
    carry();
    require(delivered == std::vector<std::uint8_t>{7}, "what the board hears reaches the root");

    // The board stops answering: the radio is lost after `silent_ms`.
    for (std::uint64_t end = now + gateway::silent_ms + gateway::heartbeat_ms + 40; now < end; now += 20)
        computer.poll(now);

    require(!computer.up() && !computer.writable(0), "a board that does not answer is lost");
    board.poll(now);
    require(!board.computer(), "and the board knows the computer is gone");
}

} // namespace

int main() {
    base64();
    records();
    flow();
    std::cout << "gateway: base64, records and flow\n";
    return 0;
}
