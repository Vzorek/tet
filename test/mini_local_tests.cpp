// A board's own play in mini games: Outbox, LocalLog and LocalPlay on the golden package
// (tet/docs/mini-root-games.md, step 6).

#include "bricks/tet/library.hpp"
#include "bricks/tet/mini/local_log.hpp"
#include "bricks/tet/mini/local_play.hpp"
#include "bricks/tet/mini/neighborhood.hpp"
#include "bricks/tet/mini/outbox.hpp"
#include "bricks/tet/mini/state_carrier.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace mini = bricks::tet::mini;
using bricks::chronicler::Chronicler;
using Bytes = std::vector<std::uint8_t>;
using Play = mini::LocalPlay;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

Bytes read_hex(const std::string& path) {
    std::ifstream input(path);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    Bytes out;

    for (std::size_t i = 0; i + 1 < text.size() && text[i] != '\n'; i += 2)
        out.push_back(static_cast<std::uint8_t>(std::stoul(text.substr(i, 2), nullptr, 16)));

    return out;
}

mini::DataWords request_layout() {
    mini::DataWords out{};
    out.fill(mini::undeclared);
    out[1] = 1; // claim: team
    return out;
}

/// The frame an Airtime source wrote, or nothing.
std::optional<Bytes> sent(mini::Outbox& outbox, std::uint64_t now) {
    Bytes out(mini::frame_bytes);
    const auto frame = outbox.poll(now, out);

    if (!frame)
        return std::nullopt;

    require(!frame->nearby, "requests go by Flood");
    out.resize(frame->bytes);
    return out;
}

std::vector<std::uint32_t> sequences(const Bytes& bytes) {
    const auto frame = mini::RequestFrame::read(bytes, request_layout());
    require(frame.has_value(), "a request frame decodes");
    std::vector<std::uint32_t> out;

    for (std::size_t i = 0; i < frame->requests.count; ++i)
        out.push_back(frame->first + static_cast<std::uint32_t>(i));

    return out;
}

Bytes ack(std::uint32_t run, std::uint32_t owner, std::uint32_t sequence) {
    mini::AckFrame frame{.run = run};
    frame.add({.owner = owner, .sequence = sequence});
    Bytes out(mini::frame_bytes);
    out.resize(*frame.write(out));
    return out;
}

void outbox() {
    mini::Outbox box;
    box.open(3, 7);
    require(!sent(box, 0), "nothing to send");
    require(box.push(1, std::array{1u}) == 1u && box.push(1, std::array{0u}) == 2u, "sequences count from 1");
    require(sequences(*sent(box, 0)) == std::vector<std::uint32_t>{1, 2}, "the oldest and those after it, at once");

    // Retries after 1 s, doubling to 8 s.
    std::vector<std::uint64_t> times;

    for (std::uint64_t now = 1; now <= 30'000 && times.size() < 5; ++now) {
        if (sent(box, now))
            times.push_back(now);
    }

    require(times == std::vector<std::uint64_t>{1000, 3000, 7000, 15'000, 23'000}, "1 s, 2 s, 4 s, 8 s, 8 s");

    // Acks are cumulative and for this owner and run only; what is left goes out again at once.
    require(box.push(1, std::array{1u}) == 3u, "a third");
    require(box.receive(ack(4, 7, 3)) && box.requests().size() == 3, "another run's ack is ignored");
    require(box.receive(ack(3, 8, 3)) && box.requests().size() == 3, "another owner's ack is ignored");
    require(box.receive(ack(3, 7, 2)) && box.requests().size() == 1 && box.acked() == 2, "acked up to 2");
    require(sequences(*sent(box, 23'001)) == std::vector<std::uint32_t>{3}, "the rest at once");
    require(!box.receive(Bytes{mini::StateFrame::tag}), "not an ack frame");

    // At most 8 unacknowledged.
    for (std::uint32_t i = 0; i < 7; ++i)
        require(box.push(1, std::array{1u}).has_value(), "room");

    require(box.full() && !box.push(1, std::array{1u}), "a ninth is refused");

    // A restart: the checkpoint's counters and requests, resent from the oldest.
    mini::Outbox restarted;
    restarted.open(3, 7, box.made(), 2);

    for (const auto& request : box.requests())
        require(restarted.restore(request), "requests restore in order");

    require(!restarted.restore(box.requests()[0]), "a request already restored is refused");
    require(sequences(*sent(restarted, 0)).front() == 3, "after a restart it sends again from the oldest");
}

void local_log() {
    esp_partition_t flash(16 * 4096);
    mini::LocalLog::Checkpoint image;
    {
        auto log = Chronicler::create(&flash, 1, false);
        mini::LocalLog journal(log);
        bool any = false;
        journal.recover(image, [&] { any = true; }, [&](auto) { any = true; }, [&](auto) { any = true; });
        require(!any, "a fresh log has nothing");

        // The worst case: every count at its bound, every number at its widest.
        mini::LocalLog::Checkpoint worst{.next_sequence = 0xffffffffu, .notices = 0xffffffffu, .made = 0xffffffffu,
                                         .acked = 0xffffffffu};
        worst.state_count = mini::LocalLog::state_words;
        worst.state.fill(0xffffffffu);
        worst.lvar_count = mini::LvarTable::capacity;
        worst.lvars.fill({.owner = mini::max_owner, .slot = 255, .value = 0xffffffffu});
        worst.outbox_count = mini::Outbox::capacity;

        for (auto& request : worst.outbox) {
            request = {.sequence = 0xffffffffu, .type = 255, .words = 33, .bytes = mini::Outbox::max_data_bytes};
            request.data.fill(0x7f);
        }

        journal.checkpoint(worst);
        const std::array words{5u, 70'000u, 1u};
        journal.append(mini::LocalLog::Event{.code = 4, .words = words});
        journal.append(mini::LocalLog::Notice{.number = 3, .type = 2, .game_time = 9000, .data = words});
    }

    auto reloaded = Chronicler::load(&flash, 1, false);
    mini::LocalLog journal(*reloaded);
    std::vector<std::string> seen;
    journal.recover(
        image, [&] { seen.push_back("checkpoint"); },
        [&](const mini::LocalLog::Event& event) {
            require(event.code == 4 && std::ranges::equal(event.words, std::array{5u, 70'000u, 1u}), "the event");
            seen.push_back("event");
        },
        [&](const mini::LocalLog::Notice& notice) {
            require(notice.number == 3 && notice.type == 2 && notice.game_time == 9000 && notice.data.size() == 3,
                    "the notice");
            seen.push_back("notice");
        });

    require(seen == std::vector<std::string>{"checkpoint", "event", "notice"}, "the checkpoint, then its suffix");
    require(image.state_count == 64 && image.lvar_count == 256 && image.outbox_count == 8 &&
                image.outbox[7].bytes == mini::Outbox::max_data_bytes && image.lvars[255].owner == mini::max_owner,
            "the worst-case checkpoint round-trips");

    // A record torn at any write is dropped whole; the records before it survive.
    std::size_t lost = 0, kept = 0;

    for (int writes = 0; writes < 8; ++writes) {
        esp_partition_t torn(16 * 4096);
        {
            auto log = Chronicler::create(&torn, 1, false);
            mini::LocalLog journal(log);
            journal.recover(image, [] {}, [](auto) {}, [](auto) {});
            journal.checkpoint({});
            journal.append(mini::LocalLog::Event{.code = 1, .words = std::array{1u}});
            torn.writes_until_failure = writes;

            try {
                journal.append(mini::LocalLog::Event{.code = 2, .words = std::array{2u}});
            } catch (const std::exception&) {
            }

            torn.writes_until_failure = -1;
        }

        auto log = Chronicler::load(&torn, 1, false);
        mini::LocalLog recovered(*log);
        std::vector<std::uint8_t> codes;
        recovered.recover(image, [] {}, [&](const auto& event) { codes.push_back(event.code); }, [](auto) {});
        require(codes == std::vector<std::uint8_t>{1} || codes == std::vector<std::uint8_t>{1, 2},
                "a torn record is dropped, never half read");
        lost += codes.size() == 1;
        kept += codes.size() == 2;
    }

    require(lost && kept, "some writes tore the record and some completed it");
}

/// The golden package's player and the codes it uses.
constexpr std::uint32_t team_key = 0xdd0e9ae0, best = 131073, points = 131075;
enum Word : std::size_t { Team, Carrying, Cheer, Finished, CelebrateDue, Best, PointsRed, PointsBlue, Picks };

const std::array slots{
    mini::LvarTable::Slot{.code = best, .key = 0, .kind = bayou::LvarKind::Max, .max = 300},
    mini::LvarTable::Slot{.code = points, .key = 0, .kind = bayou::LvarKind::Keyed},
    mini::LvarTable::Slot{.code = points, .key = 1, .kind = bayou::LvarKind::Keyed},
};

/// Boards' MACs are their owner ids; class 1 (player) is owners 1–8, whose word 1 is `carrying`.
struct Setup final : mini::StateCarrier::Directory {
    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        return mac >= 1 && mac <= 8 ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(mac)) : std::nullopt;
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t, std::uint8_t index) const override {
        return index == Carrying ? std::optional<std::uint32_t>(65538) : std::nullopt;
    }
};

/// One board: its class, carrier, outbox and play, over a flash that outlives restarts.
struct Board {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<Chronicler> log;
    std::unique_ptr<mini::StateCarrier> carrier;
    mini::Outbox outbox;
    std::unique_ptr<Play> play;

    Board(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh,
          std::uint64_t now = 0) {
        game = load();
        if (fresh)
            log.emplace(Chronicler::create(&flash, 1, false));
        else
            log.emplace(std::move(*Chronicler::load(&flash, 1, false)));
        carrier = std::make_unique<mini::StateCarrier>([] { return std::uint64_t{3}; }, setup, slots);
        play = std::make_unique<Play>(*game, *log, *carrier, outbox);
        const std::array row{bayou::SetupEntry{.key = team_key, .value = 1}};
        play->open(5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .run_seed = 9, .row = row}, {}, now);
    }

    /// A frame from owner `from` (heard from its own board) with a carrying value and a points component.
    void hear(std::uint32_t from, std::uint32_t carrying, std::uint32_t blue_points, std::uint64_t now) {
        mini::StateFrame frame{.run = 5, .owner = from, .sequence = 1};
        frame.add(mini::StateFrame::Value{.index = Carrying, .value = carrying});
        frame.add(mini::StateFrame::Component{.owner = from, .slot = 2, .value = blue_points});
        Bytes bytes(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        require(carrier->receive(from, bytes, now), "a state frame");
    }
};

void local_play(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    using R = Play::Result;
    Play::State before_restart{};
    {
        Board board(load, flash, true);
        auto& play = *board.play;
        require(play.state()[Team] == 1 && play.sequence() == 1, "a fresh start from the setup");

        // pick: carrying is a neighborhood field, picks a local GCounter, both words of the state.
        require(play.input("pick", {.now = 10, .game = 10}) == R::Applied, "pick");
        require(play.state()[Carrying] == 1 && play.state()[Picks] == 1 && play.sequence() == 2, "picked");

        // score needs a neighbour carrying; its contribution reaches the carrier's table as this board's component.
        require(play.input("score", {.now = 20, .game = 20}) == R::Refused, "nobody near carries");
        board.hear(3, 1, 4, 20);
        require(play.input("score", {.now = 30, .game = 30}) == R::Applied, "scored");
        const auto blue = *board.carrier->lvars().slot_of(points, 1);
        require(play.state()[PointsBlue] == 1 && board.carrier->lvars().value(blue) == 5 &&
                    board.carrier->lvars().value(0) == 120,
                "own components join the table: 4 heard + 1 own, best 120");

        // claim reads the joined points as a threshold, then sends a request to the outbox.
        require(play.input("claim", {.now = 40, .game = 40}) == R::Refused, "5 points are not 10");
        board.hear(3, 1, 9, 40);
        require(play.input("claim", {.now = 50, .game = 50}) == R::Applied, "claimed");
        require(board.outbox.requests().size() == 1 && board.outbox.made() == 1, "a request waits for its ack");

        // Notices apply in order only; won's reaction finishes and schedules the celebration from its game time.
        const std::array won{7u, 300u, 1u};
        require(play.notice(2, 2, won, {.now = 60, .game = 5000}) == R::Ignored, "notice 2 before notice 1");
        require(play.notice(1, 1, std::array{0u}, {.now = 60, .game = 5000}) == R::Applied, "bonus: no reaction");
        require(play.notice(2, 2, won, {.now = 70, .game = 5000}) == R::Applied, "won");
        require(play.notice(2, 2, won, {.now = 80, .game = 5000}) == R::Ignored, "won again");
        require(play.state()[Finished] == 1 && play.state()[CelebrateDue] == 6000 && play.notices() == 2, "finished");
        require(play.due({.now = 90, .game = 5999}) == R::Ignored, "not due yet");
        require(play.due({.now = 100, .game = 6000}) == R::Applied && play.state()[Cheer] == 1, "celebrated");

        // A scored-out board no longer scores: its own field, atMost.
        require(play.input("score", {.now = 110, .game = 6010}) == R::Refused, "finished boards do not score");
        before_restart = play.state();
    }

    // After a restart the board replays its journal, not its adapter, and reaches the same state; acks were not
    // journaled, so the claim is sent again.
    {
        Board board(load, flash, false, 1000);
        require(board.play->state() == before_restart && board.play->sequence() == 5 && board.play->notices() == 2,
                "the same state, sequence and notices after a restart");
        require(board.outbox.requests().size() == 1 && board.outbox.requests()[0].sequence == 1,
                "the unacknowledged claim waits again");
        require(sequences(*sent(board.outbox, 1000)) == std::vector<std::uint32_t>{1}, "and is resent");
    }
}

/// The board's next state frame, as a neighbour that hears it from the board's own MAC takes its beacon.
mini::Neighborhood::Heard beacon(Board& board, mini::Neighborhood& neighbour, std::uint64_t now) {
    Bytes bytes(mini::frame_bytes);
    const auto sent = board.carrier->poll(now, bytes);
    require(sent.has_value(), "a state frame goes out");
    bytes.resize(sent->bytes);

    const auto frame = mini::StateFrame::read(bytes);
    require(frame.has_value(), "a state frame decodes");
    std::vector<mini::Neighborhood::Value> values;

    for (const auto& value : frame->beacon())
        values.push_back({.code = *board.setup.neighborhood_code(frame->owner, value.index), .value = value.value});

    return neighbour.hear(frame->owner, frame->sequence, values, now);
}

void beacon_sequence(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(32 * 4096);
    using R = Play::Result;
    using Heard = mini::Neighborhood::Heard;
    mini::Neighborhood neighbour;
    {
        Board board(load, flash, true);
        require(beacon(board, neighbour, 0) == Heard::Newer, "the first beacon");
        require(beacon(board, neighbour, 5000) == Heard::Same, "nothing changed: still near");

        // A reaction changes the state as an event does, so neighbours must take the beacon after it as news.
        require(board.play->notice(1, 1, std::array{0u}, {.now = 6000, .game = 6000}) == R::Applied, "bonus");
        require(board.play->notice(2, 2, std::array{7u, 300u, 1u}, {.now = 6000, .game = 6000}) == R::Applied, "won");
        require(beacon(board, neighbour, 10'000) == Heard::Newer, "the beacon after a reaction is news");
    }

    // A restarted board beacons from where it was, within the neighbour's 20 s memory, and is heard.
    Board board(load, flash, false, 12'000);
    require(beacon(board, neighbour, 12'000) == Heard::Same, "after a restart: the same beacon, not an older one");
    require(board.play->input("pick", {.now = 13'000, .game = 13'000}) == R::Applied, "pick");
    require(beacon(board, neighbour, 13'000) == Heard::Newer && neighbour.aggregate(bayou::Observation::NeighborhoodMax,
                                                                                      65538, 13'000) == 1,
            "and its next change is news");
}

void outbox_bounds(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    using R = Play::Result;
    {
        Board board(load, flash, true);
        board.hear(3, 1, 10, 0);

        for (std::uint64_t i = 0; i < 8; ++i)
            require(board.play->input("claim", {.now = i, .game = 0}) == R::Applied, "claims while there is room");

        const auto state = board.play->state();
        require(board.play->input("claim", {.now = 9, .game = 0}) == R::Full && board.play->sequence() == 9 &&
                    board.play->state() == state,
                "a ninth unacked request refuses its event");

        // Once acked, 8 more fit; a restart then still holds only what the journal leaves unacked.
        require(board.outbox.receive(ack(5, 2, 8)) && board.outbox.requests().empty(), "acked");

        for (std::uint64_t i = 0; i < 8; ++i)
            require(board.play->input("claim", {.now = 20 + i, .game = 0}) == R::Applied, "8 more");

        // 40 picks pass the 32-record checkpoint.
        for (std::uint64_t i = 0; i < 40; ++i)
            require(board.play->input("pick", {.now = 100 + i, .game = 0}) == R::Applied, "picks");
    }

    Board board(load, flash, false);
    require(board.outbox.requests().size() == 8 && board.outbox.requests()[0].sequence == 9,
            "after a restart: the 8 unacked claims, not 16");
    require(board.play->state()[Picks] == 40 && board.play->sequence() == 57, "every event replayed");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: mini_local_tests <package-v4-mini-golden.hex>");
    outbox();
    local_log();

    const auto bytes = read_hex(argv[1]);
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    bricks::tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = bricks::tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("player");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    local_play(load);
    beacon_sequence(load);
    outbox_bounds(load);
    std::cout << "mini outbox, local log and local play passed\n";
}
