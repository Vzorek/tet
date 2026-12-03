// The root's side of mini games: RootLog, RootPlay, AckBatch, NoticeFeed and the register's notification head, on
// the golden package (tet/docs/mini-root-games.md, step 6).

#include "bricks/tet/library.hpp"
#include "bricks/tet/mini/ack_batch.hpp"
#include "bricks/tet/mini/notice_feed.hpp"
#include "bricks/tet/mini/root_log.hpp"
#include "bricks/tet/mini/root_play.hpp"
#include "bricks/tet/mini/state_carrier.hpp"
#include "bricks/tet/run_control.hpp"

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
using Words = std::vector<std::uint32_t>;
using Result = mini::RootPlay::Result;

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

template <class Source> std::optional<Bytes> sent(Source& source, std::uint64_t now, bool* nearby = nullptr) {
    Bytes out(mini::frame_bytes);
    const auto frame = source.poll(now, out);

    if (!frame)
        return std::nullopt;

    if (nearby)
        *nearby = frame->nearby;

    out.resize(frame->bytes);
    return out;
}

void root_log() {
    esp_partition_t flash(32 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    {
        mini::RootLog journal(log, &flash);
        bool any = false;
        journal.recover([&](const auto&) { any = true; }, [&](const auto&) { any = true; });
        require(!any, "a fresh root log has nothing");

        // 40 notifications, one per record, then a checkpoint, then two records after it.
        for (std::uint32_t n = 1; n <= 40; ++n) {
            mini::RootLog::Record record{.owner = n % 5 + 1, .sequence = n, .code = 1, .words = {n % 2},
                                         .reads = {{.slot = 2, .value = n}}, .notices = n};
            record.emitted = mini::RootLog::Notice{.number = n, .type = 2, .data = {7, 300, n % 2}};
            require(journal.append(record), "room");
        }

        require(journal.checkpoint({.state = {0, 5, 0}, .owners = {{3, 9}}, .floors = {{2, 40}}, .notices = 40,
                                    .events = 4}),
                "checkpoint");
        require(journal.append({.kind = mini::RootLog::event_kind, .code = 1, .words = {1}, .notices = 40}), "event");
        require(journal.append({.owner = 3, .sequence = 10, .code = 1, .words = {0}, .notices = 40}), "request");
        require(journal.notice(17)->data == Words{7, 300, 1} && journal.notice(40)->number == 40 && !journal.notice(41),
                "notices read back through the index");
    }

    mini::RootLog journal(log, &flash);
    std::optional<mini::RootLog::Checkpoint> checkpoint;
    std::vector<char> kinds;
    journal.recover([&](const auto& image) { checkpoint = image; },
                    [&](const mini::RootLog::Record& record) { kinds.push_back(static_cast<char>(record.kind)); });
    require(checkpoint && checkpoint->notices == 40 && checkpoint->events == 4 && checkpoint->owners.size() == 1 &&
                checkpoint->floors[0].value == 40,
            "the newest checkpoint");
    require(kinds == std::vector<char>{'E', 'Q'} && journal.since() == 2, "then only the records after it");
    require(journal.notice(1)->data == Words{7, 300, 1} && journal.notice(33)->number == 33,
            "the notice index is rebuilt on recovery");
}

constexpr std::uint32_t best = 131073, points = 131075;
enum Word : std::size_t { Open, RefereeRed, RefereeBlue };

const std::array slots{
    mini::LvarTable::Slot{.code = best, .key = 0, .kind = bayou::LvarKind::Max, .max = 300},
    mini::LvarTable::Slot{.code = points, .key = 0, .kind = bayou::LvarKind::Keyed},
    mini::LvarTable::Slot{.code = points, .key = 1, .kind = bayou::LvarKind::Keyed},
};

struct Setup final : mini::StateCarrier::Directory {
    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        return static_cast<std::uint32_t>(mac);
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t, std::uint8_t) const override {
        return std::nullopt;
    }
};

/// The root, its carrier, acks and play over a flash that outlives restarts; the root is owner 1.
struct Root {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<Chronicler> log;
    std::unique_ptr<mini::StateCarrier> carrier;
    mini::AckBatch acks;
    std::unique_ptr<mini::RootPlay> play;
    std::vector<std::uint32_t> notified;

    Root(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh) {
        game = load();

        if (fresh)
            log.emplace(Chronicler::create(&flash, 1, false));
        else
            log.emplace(std::move(*Chronicler::load(&flash, 1, false)));

        carrier = std::make_unique<mini::StateCarrier>([] { return std::uint64_t{5}; }, setup, slots);
        play = std::make_unique<mini::RootPlay>(*game, *log, &flash, *carrier, acks);
        play->on_notice = [this](const mini::RootLog::Notice& notice) { notified.push_back(notice.number); };
        play->open(5, 1);
    }

    /// Owner `from`'s blue points, as heard from a board.
    void hear(std::uint32_t from, std::uint32_t blue) {
        mini::StateFrame frame{.run = 5, .owner = from, .sequence = 1};
        frame.add(mini::StateFrame::Component{.owner = from, .slot = 2, .value = blue});
        Bytes bytes(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        carrier->receive(from, bytes, 0);
    }

    std::vector<mini::AckFrame::Acked> drain_acks() {
        std::vector<mini::AckFrame::Acked> out;

        while (const auto bytes = sent(acks, 0)) {
            const auto frame = mini::AckFrame::read(*bytes);
            require(frame.has_value(), "an ack frame");
            out.insert(out.end(), frame->entries().begin(), frame->entries().end());
        }

        return out;
    }

    /// The beacon sequence the root's carrier sends: the count of root events applied.
    std::uint32_t beacon() {
        const auto bytes = sent(*carrier, 0);
        require(bytes.has_value(), "a state frame");
        return mini::StateFrame::read(*bytes)->sequence;
    }
};

using Acks = std::vector<mini::AckFrame::Acked>;

void root_play(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    mini::RootPlay::State before{};
    {
        Root root(load, flash, true);
        auto& play = *root.play;
        require(play.state()[Open] == 1 && play.notices() == 0, "a fresh root");
        require(play.request_words()[1] == 1 && play.request_words()[2] == mini::undeclared, "claim takes one word");

        // Two boards claim the blue win at once: the first wins, the second's guard is false but consumes its sequence.
        root.hear(3, 12);
        require(play.request(3, 1, 1, std::array{1u}) == Result::Applied, "the first claim");
        require(play.request(4, 1, 1, std::array{1u}) == Result::Applied, "the second, journaled though refused");
        require(play.state()[Open] == 0 && play.notices() == 1 && root.notified == std::vector<std::uint32_t>{1},
                "exactly one won");
        require(play.notice(1)->data == Words{7, 300, 1}, "won with its data");
        require(root.drain_acks() == Acks{{.owner = 3, .sequence = 1}, {.owner = 4, .sequence = 1}},
                "both acknowledged after their records");

        // Duplicates are acknowledged again; a gap drops the rest; data out of range are journaled as refused.
        require(play.request(3, 1, 1, std::array{1u}) == Result::Duplicate &&
                    root.drain_acks() == Acks{{.owner = 3, .sequence = 1}},
                "a duplicate is acknowledged again");
        require(play.request(3, 3, 1, std::array{1u}) == Result::Gap && play.applied(3) == 1, "a gap");
        require(play.request(0, 1, 1, std::array{0u}) == Result::Refused &&
                    play.request(mini::max_owner + 1, 1, 1, std::array{0u}) == Result::Refused && root.acks.empty(),
                "an owner no ack can carry is refused");
        require(play.request(5, 1, 1, std::array{2u}) == Result::Applied && play.applied(5) == 1 && play.notices() == 1,
                "out-of-range data consume the sequence and do nothing");

        // A request frame: in order, stopping at a gap.
        mini::RequestFrame frame{.run = 5, .owner = 6, .first = 1};
        frame.requests.add(1, std::array{0u});
        frame.requests.add(1, std::array{1u});
        Bytes bytes(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        require(play.receive(bytes) && play.applied(6) == 2, "a frame's requests in order");
        frame.first = 4;
        bytes.resize(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        require(play.receive(bytes) && play.applied(6) == 2, "a frame after a gap is dropped");
        root.drain_acks();

        // The operator's button: a root event through the adapter, contributing to the root's own component.
        require(play.input("award-red", {.now = 1, .game = 1}) == Result::Applied, "award");
        require(play.state()[RefereeRed] == 5 && play.notices() == 2 && root.notified.back() == 2, "bonus");
        require(play.input("nothing", {.now = 2, .game = 2}) == Result::Ignored, "the adapter ignores it");
        const auto red = *root.carrier->lvars().slot_of(points, 0);
        require(root.carrier->lvars().value(red) == 5, "the root's component joins its table");
        before = play.state();
    }

    // A restart: the newest checkpoint and the records after it give the same root; LVar reads never decrease, as
    // the floors hold what records read even though the restarted table is empty.
    Root root(load, flash, false);
    auto& play = *root.play;
    require(play.state() == before && play.notices() == 2 && play.applied(3) == 1 && play.applied(6) == 2,
            "the same root after a restart");
    require(root.notified.empty(), "replay does not push its notices again");
    require(play.notice(1)->data == Words{7, 300, 1} && play.notice(2)->data == Words{0}, "notices read back");
    const auto blue = *root.carrier->lvars().slot_of(points, 1);
    require(root.carrier->lvars().value(blue) == 0 && play.lvar(blue) == 12,
            "the winning claim read 12 blue points; the empty table reads no less");
    require(play.request(4, 1, 1, std::array{1u}) == Result::Duplicate, "a duplicate after a restart");
    require(play.request(7, 1, 1, std::array{1u}) == Result::Applied && play.notices() == 2, "still closed");

    // 40 more records pass a checkpoint; another restart replays at most 32.
    for (std::uint32_t i = 2; i < 42; ++i)
        require(play.request(7, i, 1, std::array{0u}) == Result::Applied, "requests");

    const auto state = play.state();
    Root again(load, flash, false);
    require(again.play->state() == state && again.play->applied(7) == 41, "after a checkpoint");
}

/// Owner 3 sends 31 requests (claims for red, whose guard is false), so the next record is the 32nd: a checkpoint
/// follows it.
void fill_to_checkpoint(Root& root) {
    for (std::uint32_t sequence = 1; sequence < mini::RootLog::checkpoint_every; ++sequence)
        require(root.play->request(3, sequence, 1, std::array{0u}) == Result::Applied, "a request");
}

void recovery(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // The request whose record triggers a checkpoint is in the checkpoint: after a restart its owner's sequence is
    // known, so a retransmission is a duplicate and the next one applies.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
            fill_to_checkpoint(root);
            require(root.play->request(4, 1, 1, std::array{0u}) == Result::Applied, "the 32nd record");
        }

        Root root(load, flash, false);
        require(root.play->applied(4) == 1, "the checkpointing request survives a restart");
        require(root.play->request(4, 1, 1, std::array{0u}) == Result::Duplicate, "its retransmission is a duplicate");
        require(root.play->request(4, 2, 1, std::array{0u}) == Result::Applied, "and the next one applies");
    }

    // Likewise a root event: the checkpoint counts it, so recovery seeds the next event as the live root would.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
            fill_to_checkpoint(root);
            require(root.play->input("award-red", {.now = 1, .game = 1}) == Result::Applied, "the 32nd record");
        }

        Root root(load, flash, false);
        require(root.beacon() == 1 && root.play->notices() == 1 && root.notified.empty(),
                "the checkpoint counts the event that triggered it");
    }

    // A checkpoint too large to encode (many owners) marks the log full instead of throwing; the request whose record
    // was journaled is still applied and acknowledged, and survives a restart.
    {
        esp_partition_t flash(128 * 4096);
        std::uint32_t last = 0;
        {
            Root root(load, flash, true);

            for (std::uint32_t owner = 1000; !root.play->full(); ++owner) {
                require(owner < mini::max_owner, "the checkpoint outgrows its bound");
                require(root.play->request(owner, 1, 1, std::array{0u}) == Result::Applied, "each owner's request");
                last = owner;
            }

            require(root.play->applied(last) == 1 && root.drain_acks().back().owner == last,
                    "the last request applied and acknowledged");
            require(root.play->request(last + 1, 1, 1, std::array{0u}) == Result::Full, "then the root is full");
        }

        Root root(load, flash, false);
        require(root.play->applied(last) == 1, "the last request survives a restart");
    }

    // A record holds whether its request applied, so replay notices any other outcome, even one that emits nothing:
    // here a claim journaled as applied whose guard is false over the blue points it read.
    {
        esp_partition_t flash(64 * 4096);
        { Root root(load, flash, true); }
        {
            auto log = std::move(*Chronicler::load(&flash, 1, false));
            mini::RootLog journal(log, &flash);
            journal.recover([](const auto&) {}, [](const auto&) {});
            require(journal.append({.owner = 3, .sequence = 1, .code = 1, .words = {1}, .reads = {{.slot = 2}},
                                    .applied = true}),
                    "a forged record");
        }

        bool refused = false;

        try {
            Root root(load, flash, false);
        } catch (const std::runtime_error&) {
            refused = true;
        }

        require(refused, "a record that replays with another outcome stops recovery");
    }
}

void full_root(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(4 * 4096);
    Root root(load, flash, true);
    std::uint32_t sequence = 1;

    while (root.play->request(3, sequence, 1, std::array{0u}) == Result::Applied)
        ++sequence;

    root.drain_acks();
    require(root.play->full() && sequence > 10, "the journal fills");
    require(root.play->request(3, sequence, 1, std::array{0u}) == Result::Full &&
                root.play->request(3, 1, 1, std::array{0u}) == Result::Duplicate && root.acks.empty(),
            "a full root acknowledges nothing, not even duplicates");
}

void ack_batch() {
    mini::AckBatch acks;
    acks.open(9);

    for (std::uint32_t owner = 1; owner <= 30; ++owner)
        acks.add(owner, owner);

    acks.add(1, 5);
    acks.add(1, 3);
    bool nearby = true;
    const auto first = mini::AckFrame::read(*sent(acks, 0, &nearby));
    require(!nearby && first && first->count == mini::AckFrame::max_owners && first->acked[0].sequence == 5,
            "by Flood, 25 owners, the highest sequence each");
    const auto second = mini::AckFrame::read(*sent(acks, 0));
    require(second && second->count == 5 && !sent(acks, 0), "the rest, then nothing");

    // An owner no ack frame can carry is not batched, so it cannot stall the batch.
    acks.add(0, 1);
    acks.add(mini::max_owner + 1, 1);
    require(acks.empty() && !sent(acks, 0), "invalid owners are ignored");
}

/// A board's side of the feed: applies notices in order into a list.
struct Listener {
    std::vector<std::uint32_t> applied{};
    bool refuse = false;

    mini::NoticeFeed::Apply apply() {
        return [this](const mini::NoticeFeed::Notice& notice) {
            if (refuse)
                return false;

            applied.push_back(notice.number);
            return true;
        };
    }
};

struct Notes final : mini::NoticeFeed::Store {
    std::vector<mini::NoticeFeed::Notice> list;

    std::uint32_t count() const override {
        return static_cast<std::uint32_t>(list.size());
    }

    std::optional<mini::NoticeFeed::Notice> notice(std::uint32_t number) const override {
        return number && number <= list.size() ? std::optional(list[number - 1]) : std::nullopt;
    }

    void add(std::uint32_t data) {
        list.push_back({.number = count() + 1, .type = 2, .data = {7, data, 1}});
    }
};

mini::DataWords notification_words() {
    mini::DataWords out{};
    out.fill(mini::undeclared);
    out[1] = 1;
    out[2] = 3;
    return out;
}

void notice_feed() {
    std::uint64_t seed = 1;
    const auto random = [&seed] { return seed = seed * 6364136223846793005u + 1442695040888963407u; };
    Notes notes;
    mini::NoticeFeed root(random, notification_words());
    root.open_root(5, notes);
    Listener a_list, b_list;
    mini::NoticeFeed a(random, notification_words()), b(random, notification_words());
    a.open_board(5, 0, a_list.apply());
    b.open_board(5, 0, b_list.apply());
    std::vector<std::uint32_t> heads;
    a.on_head = [&](std::uint32_t head) { heads.push_back(head); };

    // Pushes by Flood; A misses notice 2: it applies 1, drops 3 and knows it is behind.
    for (std::uint32_t data = 1; data <= 3; ++data) {
        notes.add(data);
        root.push(notes.count());
        bool nearby = true;
        const auto frame = sent(root, 0, &nearby);
        require(frame && !nearby, "a push goes by Flood");

        if (data != 2)
            require(a.receive(*frame, 0), "a notices frame");
    }

    require(a_list.applied == std::vector<std::uint32_t>{1} && a.head() == 3 && heads.back() == 3,
            "1 applied, 3 dropped, the head learned");

    // A fetches 2–3 from its neighbours; the root answers within 100 ms.
    const auto fetch = sent(a.fetcher(), 0);
    require(fetch && mini::FetchFrame::read(*fetch)->first == 2 && mini::FetchFrame::read(*fetch)->count == 2,
            "a fetch for 2 and 3");
    require(root.receive(*fetch, 0) && root.answering(), "the root will answer");
    std::optional<Bytes> answer;

    for (std::uint64_t now = 0; now <= 100 && !answer; ++now)
        answer = sent(root, now);

    require(answer.has_value() && a.receive(*answer, 100) && a_list.applied == std::vector<std::uint32_t>{1, 2, 3},
            "2 and 3 applied in order");

    // B was away for 3 notices: it learns the head from a register and fetches; A and the root both hold them, and
    // whoever answers first silences the other.
    b.learn_head(3);
    const auto b_fetch = sent(b.fetcher(), 1000);
    require(b_fetch.has_value(), "B fetches");
    require(a.receive(*b_fetch, 1000) && root.receive(*b_fetch, 1000) && a.answering() && root.answering(),
            "both could answer");
    std::optional<Bytes> first;
    bool root_first = false;

    for (std::uint64_t now = 1000; now <= 1100 && !first; ++now) {
        if ((first = sent(a, now)))
            break;

        if ((first = sent(root, now)))
            root_first = true;
    }

    require(first.has_value(), "one answers");
    (root_first ? a : root).receive(*first, 1100);
    require(!a.answering() && !root.answering(), "the other heard it and stays quiet");
    require(b.receive(*first, 1100) && b_list.applied == std::vector<std::uint32_t>{1, 2, 3}, "B caught up");

    // While behind and unanswered, fetches back off: 1 s, 2 s, 4 s, 8 s, 8 s.
    mini::NoticeFeed c(random, notification_words());
    Listener c_list;
    c.open_board(5, 0, c_list.apply());
    c.learn_head(2);
    std::vector<std::uint64_t> times;

    for (std::uint64_t now = 0; now <= 30'000 && times.size() < 6; ++now) {
        if (sent(c.fetcher(), now))
            times.push_back(now);
    }

    require(times == std::vector<std::uint64_t>{0, 1000, 3000, 7000, 15'000, 23'000}, "fetch backoff");

    // A board that cannot apply a notice yet (its outbox full) keeps it unapplied and fetches it again later.
    Listener d_list{.refuse = true};
    mini::NoticeFeed d(random, notification_words());
    d.open_board(5, 0, d_list.apply());
    d.receive(*answer, 0);
    require(d.applied() == 0 && d.head() == 3 && sent(d.fetcher(), 0).has_value(), "refused, then fetched again");

    // The ring keeps about 1 KiB of the last notices applied: old ones are answered by the root only.
    mini::NoticeFeed e(random, notification_words());
    Listener e_list;
    e.open_board(5, 0, e_list.apply());

    for (std::uint32_t n = 1; n <= 200; ++n) {
        mini::NoticesFrame frame{.run = 5, .first = n};
        frame.notices.add(2, std::array{7u, 300'000u, 1u});
        Bytes bytes(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        e.receive(bytes, 0);
    }

    const auto fetch_old = [&](std::uint32_t first) {
        const mini::FetchFrame frame{.run = 5, .first = first, .count = 1};
        Bytes bytes(mini::frame_bytes);
        bytes.resize(*frame.write(bytes));
        e.receive(bytes, 0);
        const auto out = e.answering();
        sent(e, 1000);
        return out;
    };

    require(e.applied() == 200 && fetch_old(200) && !fetch_old(1), "the newest kept, the oldest gone");
}

void register_head() {
    using bricks::tet::RegisterPacket;
    bricks::tet::Register state{.seq = 3, .session = 9, .run = 4, .root = 0x100, .timeline = {}};
    state.timeline._boundaries.push_back(10);
    const auto with = bricks::tet::encode(RegisterPacket{.state = state, .time = 50, .head = 300});
    require(bricks::tet::decode_register_packet(with).head == 300, "the head round-trips");

    // A packet that ends after the time (as before) has head 0; a non-canonical or unterminated head is refused.
    const auto without = std::span(with).first(with.size() - 2);
    require(bricks::tet::decode_register_packet(without).head == 0, "no head reads as 0");
    auto padded = Bytes(without.begin(), without.end());
    padded.push_back(0x80);
    padded.push_back(0x00);
    auto unterminated = Bytes(without.begin(), without.end());
    unterminated.push_back(0x80);

    for (const auto& bad : {padded, unterminated}) {
        bool refused = false;

        try {
            bricks::tet::decode_register_packet(bad);
        } catch (const std::exception&) {
            refused = true;
        }

        require(refused, "a malformed head is refused");
    }
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: mini_root_tests <package-v4-mini-golden.hex>");
    root_log();
    ack_batch();
    notice_feed();
    register_head();

    const auto bytes = read_hex(argv[1]);
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    bricks::tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = bricks::tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("referee");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    root_play(load);
    full_root(load);
    recovery(load);
    std::cout << "mini root log, root play, acks, notice feed and register head passed\n";
}
