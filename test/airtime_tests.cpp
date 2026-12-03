// Airtime: one token bucket for every frame a board sends, asked in fixed priority, with a guaranteed share for the
// object transfer.
#include "bricks/tet/airtime.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <source_location>
#include <span>
#include <vector>

namespace {

using bricks::tet::Airtime;
using Priority = Airtime::Priority;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ":" << where.line() << ": " << message << "\n";
    std::exit(1);
}

/// Sends a one-byte frame tagged `tag` whenever it has one left; `remaining` 0 means it never runs out.
class Queue final : public Airtime::Source {
  public:
    Queue(std::uint8_t tag, std::size_t remaining = 0, bool nearby = true)
        : m_tag(tag), m_remaining(remaining), m_endless(remaining == 0), m_nearby(nearby) {}

    std::optional<Airtime::Frame> poll(std::uint64_t, std::span<std::uint8_t> output) override {
        if (!m_endless && m_remaining == 0)
            return std::nullopt;

        if (!m_endless)
            --m_remaining;

        output[0] = m_tag;
        return Airtime::Frame{.bytes = 1, .nearby = m_nearby};
    }

    void add(std::size_t frames) {
        m_remaining += frames;
    }

  private:
    std::uint8_t m_tag;
    std::size_t m_remaining;
    bool m_endless;
    bool m_nearby;
};

/// One frame each period, like a Trickle-limited session source.
class Beacon final : public Airtime::Source {
  public:
    Beacon(std::uint8_t tag, std::uint64_t period_ms) : m_tag(tag), m_period_ms(period_ms) {}

    std::optional<Airtime::Frame> poll(std::uint64_t local_ms, std::span<std::uint8_t> output) override {
        if (local_ms < m_next_ms)
            return std::nullopt;

        m_next_ms = local_ms + m_period_ms;
        output[0] = m_tag;
        return Airtime::Frame{.bytes = 1};
    }

  private:
    std::uint8_t m_tag;
    std::uint64_t m_period_ms;
    std::uint64_t m_next_ms = 0;
};

struct Board {
    Airtime airtime{184};
    std::vector<std::uint8_t> sent;
    std::vector<bool> flooded;

    Board() {
        airtime.send = [this](const std::vector<std::uint8_t>& bytes) {
            sent.push_back(bytes.at(0));
            flooded.push_back(true);
        };
        airtime.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            sent.push_back(bytes.at(0));
            flooded.push_back(false);
        };
    }

    /// Polls every 20 ms, as the firmware loop does, from `from_ms` up to `to_ms`.
    void run(std::uint64_t from_ms, std::uint64_t to_ms) {
        for (auto now = from_ms; now <= to_ms; now += 20)
            airtime.poll(now);
    }
};

void burst_then_rate() {
    Board board;
    Queue endless('s');
    board.airtime.attach(endless, Priority::Session);

    board.airtime.poll(0);
    require(board.sent.size() == 4, "a full bucket sends a burst of four at once");

    board.run(20, 60'000);
    const auto sent = board.sent.size();
    require(sent >= 4 + 239 && sent <= 4 + 240, "then four frames a second");
    require(board.airtime.sent(endless) == sent && board.airtime.total() == sent, "frames are counted per source");
}

void priority_and_routing() {
    Board board;
    Queue transfer('t', 10);
    Queue session('s', 2);
    Queue command('c', 1, false);
    // Attached out of order on purpose: priority decides, not the order of attachment.
    board.airtime.attach(transfer, Priority::Transfer);
    board.airtime.attach(session, Priority::Session);
    board.airtime.attach(command, Priority::Command);

    board.airtime.poll(0);
    require(board.sent == std::vector<std::uint8_t>{'c', 's', 's', 't'}, "sources are asked in priority order");
    require(board.flooded == std::vector<bool>{true, false, false, false}, "each frame goes the way its source says");
}

void idle_tokens_are_kept() {
    Board board;
    Queue later('l', 0);
    board.airtime.attach(later, Priority::Session);

    board.run(0, 10'000);
    require(board.sent.size() == 4 + 40, "an endless source takes every token");

    Board quiet;
    Queue some('q', 2);
    quiet.airtime.attach(some, Priority::Session);
    quiet.run(0, 10'000);
    some.add(10);
    quiet.airtime.poll(10'020);
    require(quiet.sent.size() == 2 + 4, "unused tokens are kept up to the burst");
}

void transfer_gets_one_in_four() {
    Board board;
    Queue session('s');
    Queue transfer('t');
    board.airtime.attach(session, Priority::Session);
    board.airtime.attach(transfer, Priority::Transfer);

    board.run(0, 60'000);
    const auto transfers = board.airtime.sent(transfer);
    const auto total = board.airtime.total();
    require(transfers * 4 >= total - 3 && transfers * 4 <= total + 3,
            "an endless session source leaves the transfer one token in four");

    for (std::size_t i = 0; i + 4 <= board.sent.size(); ++i) {
        const auto window = std::span(board.sent).subspan(i, 4);
        require(std::count(window.begin(), window.end(), 't') >= 1, "in every four frames");
    }
}

void transfer_takes_what_is_left() {
    Board board;
    Beacon beacon('b', 1000);
    Queue transfer('t');
    board.airtime.attach(beacon, Priority::Register);
    board.airtime.attach(transfer, Priority::Transfer);

    board.run(0, 60'000);
    const auto beacons = board.airtime.sent(beacon);
    require(beacons >= 60 && beacons <= 61, "a beacon keeps its pace under a transfer backlog");
    require(board.airtime.total() >= 4 + 239, "the transfer fills the rest of the budget");
}

void detach_and_slots() {
    Board board;
    Queue session('s');
    Queue transfer('t');
    board.airtime.attach(session, Priority::Session);
    board.airtime.attach(transfer, Priority::Transfer);
    board.airtime.detach(session);
    board.airtime.poll(0);
    require(board.sent == std::vector<std::uint8_t>(4, 't'), "a detached source is not asked");
    require(board.airtime.sent(session) == 0, "nor counted");

    bool refused = false;

    try {
        board.airtime.attach(session, Priority::Transfer);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "there is one transfer source");
}

} // namespace

int main() {
    burst_then_rate();
    priority_and_routing();
    idle_tokens_are_kept();
    transfer_gets_one_in_four();
    transfer_takes_what_is_left();
    detach_and_slots();
    std::cout << "Airtime tests passed\n";
}
