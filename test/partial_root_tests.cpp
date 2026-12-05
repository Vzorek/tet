// The root's side of games with a partial root: its journal records, RootPlay on the device journal, AckBatch,
// NoticeFeed and the register's notification head, on the golden package (tet/docs/partial-root-games.md, steps 6 and
// 6b).

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/partial/notice_feed.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/run_control.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <source_location>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::Airtime;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Words = std::vector<std::uint32_t>;
using Result = partial::RootPlay::Result;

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
    Bytes out(tet::frame_bytes);
    const auto frame = source.poll(now, out);

    if (!frame)
        return std::nullopt;

    if (nearby)
        *nearby = frame->nearby;

    out.resize(frame->bytes);
    return out;
}

void root_records() {
    // A request that emitted, a root event, and a snapshot round-trip.
    partial::RootRecord request{.owner = tet::max_owner,
                                .sequence = 0xffffffffu,
                                .code = 1,
                                .words = {1},
                                .reads = {{.slot = 2, .value = 12}},
                                .applied = true,
                                .notices = 40};
    request.emitted = partial::Notice{.number = 40, .type = 2, .data = {7, 300, 1}};
    const auto bytes = *request.encode();
    const auto back = partial::RootRecord::decode(bytes);
    require(partial::RootRecord::is(bytes) && back.owner == request.owner && back.sequence == request.sequence &&
                back.words == request.words && back.reads == request.reads && back.applied &&
                back.emitted == request.emitted,
            "a request record");

    const partial::RootRecord event{
        .kind = partial::RootRecord::event_kind, .code = 1, .words = {1}, .applied = true, .notices = 40};
    const auto decoded = partial::RootRecord::decode(*event.encode());
    require(decoded.kind == event.kind && decoded.code == 1 && !decoded.emitted && decoded.notices == 40, "an event");

    const partial::RootSnapshot snapshot{
        .state = {0, 5, 0}, .owners = {{3, 9}}, .floors = {{2, 40}}, .notices = 40, .events = 4};
    const auto image = partial::RootSnapshot::decode(*snapshot.encode());
    require(image.state == snapshot.state && image.owners == snapshot.owners && image.floors == snapshot.floors &&
                image.notices == 40 && image.events == 4,
            "a snapshot");

    // A corrupt owner count is refused before anything is allocated for it.
    const Bytes corrupt{partial::RootSnapshot::kind, 0, 0xff, 0xff, 0x7f, 0, 0, 0};
    bool refused = false;

    try {
        partial::RootSnapshot::decode(corrupt);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "a snapshot claiming 2 million owners");

    // Encoding never throws: a record over its bound or with more than 255 words has no bytes.
    partial::RootRecord huge{.words = Words(256, 1)};
    require(!huge.encode(), "a record that cannot be encoded");
}

constexpr std::uint32_t best = 131073, points = 131075;
enum Word : std::size_t { Open, RefereeRed, RefereeBlue };

const std::array slots{
    partial::LvarTable::Slot{.code = best, .key = 0, .kind = bayou::LvarKind::Max, .max = 300},
    partial::LvarTable::Slot{.code = points, .key = 0, .kind = bayou::LvarKind::Keyed},
    partial::LvarTable::Slot{.code = points, .key = 1, .kind = bayou::LvarKind::Keyed},
};

struct Setup final : partial::StateCarrier::Directory {
    std::optional<std::uint32_t> owner(std::uint64_t mac) const override {
        return static_cast<std::uint32_t>(mac);
    }

    std::optional<std::size_t> class_of(std::uint32_t) const override {
        return std::nullopt;
    }

    std::optional<std::uint32_t> neighborhood_code(std::uint32_t, std::uint8_t) const override {
        return std::nullopt;
    }
};

/// The root, its carrier, acks and play over a device journal that outlives restarts; the root is owner 1.
struct Root {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    tet::AckBatch acks;
    std::unique_ptr<partial::RootPlay> play;
    std::vector<std::uint32_t> notified;

    Root(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_run(Bytes{1}), "a run starts");

        // The root advertises, as if a class heard it, so its frames show its sequence.
        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{5}; }, setup, slots,
                                                          partial::StateCarrier::Plan{.advertise_ms = 5000});
        play = std::make_unique<partial::RootPlay>(*game, *journal, *carrier, acks);
        play->on_notice = [this](const partial::Notice& notice) { notified.push_back(notice.number); };
        play->open(5, 1);
    }

    /// Owner `from`'s blue points, as heard from a device.
    void hear(std::uint32_t from, std::uint32_t blue) {
        partial::StateFrame frame{.run = 5, .owner = from, .sequence = 1};
        frame.add(partial::StateFrame::Component{.owner = from, .slot = 2, .value = blue});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes));
        carrier->receive(from, bytes, 0);
    }

    std::vector<tet::AckFrame::Acked> drain_acks() {
        std::vector<tet::AckFrame::Acked> out;

        while (const auto bytes = sent(acks, 0)) {
            const auto frame = tet::AckFrame::read(*bytes);
            require(frame.has_value(), "an ack frame");
            out.insert(out.end(), frame->entries().begin(), frame->entries().end());
        }

        return out;
    }

    /// The beacon sequence the root's carrier sends: the count of root events applied.
    std::uint32_t beacon() {
        const auto bytes = sent(*carrier, 0);
        require(bytes.has_value(), "a state frame");
        return partial::StateFrame::read(*bytes)->sequence;
    }
};

using Acks = std::vector<tet::AckFrame::Acked>;

void root_play(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    partial::RootPlay::State before{};
    {
        Root root(load, flash, true);
        auto& play = *root.play;
        require(play.state()[Open] == 1 && play.notices() == 0, "a fresh root");
        require(play.request_words()[1] == 1 && play.request_words()[2] == partial::undeclared, "claim takes one word");

        // Two devices claim the blue win at once: the first wins, the second's guard is false but consumes its
        // sequence.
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
                    play.request(tet::max_owner + 1, 1, 1, std::array{0u}) == Result::Refused && root.acks.empty(),
                "an owner no ack can carry is refused");
        require(play.request(5, 1, 1, std::array{2u}) == Result::Applied && play.applied(5) == 1 && play.notices() == 1,
                "out-of-range data consume the sequence and do nothing");

        // A request frame: in order, stopping at a gap.
        partial::RequestFrame frame{.run = 5, .owner = 6, .first = 1};
        frame.requests.add(1, std::array{0u});
        frame.requests.add(1, std::array{1u});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes));
        require(play.receive(bytes) && play.applied(6) == 2, "a frame's requests in order");
        frame.first = 4;
        bytes.resize(tet::frame_bytes);
        bytes.resize(*frame.write(bytes));
        require(play.receive(bytes) && play.applied(6) == 2, "a frame after a gap is dropped");
        root.drain_acks();

        // The organizer's button: a root event through the device adapter, contributing to the root's own component.
        require(play.input("award-red", {.now = 1, .game = 1}) == Result::Applied, "award");
        require(play.state()[RefereeRed] == 5 && play.notices() == 2 && root.notified.back() == 2, "bonus");
        require(play.input("nothing", {.now = 2, .game = 2}) == Result::Ignored, "the device adapter ignores it");
        const auto red = *root.carrier->lvars().slot_of(points, 0);
        require(root.carrier->lvars().value(red) == 5, "the root's component joins its table");
        before = play.state();
    }

    // A restart replays the run (no snapshot yet) to the same root; LVar reads never decrease, as the floors hold what
    // records read even though the restarted table is empty.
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
}

void snapshots(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // A claim for blue reads 12 and wins (notice 1); 40 awards for red (notices 2–41); 260 refused claims of owner 7.
    // The 256th record is followed by a snapshot; 20 more awards (notices 42–61) come after it.
    esp_partition_t flash(64 * 4096);
    std::vector<partial::Notice> notices;
    partial::RootPlay::State before{};
    std::uint32_t beacon = 0;
    {
        Root root(load, flash, true);
        root.hear(3, 12);
        require(root.play->request(3, 1, 1, std::array{1u}) == Result::Applied && root.play->notices() == 1, "won");

        for (int i = 0; i < 40; ++i)
            require(root.play->input("award-red", {.now = 1, .game = 1}) == Result::Applied, "an award");

        for (std::uint32_t sequence = 1; sequence <= 260; ++sequence)
            require(root.play->request(7, sequence, 1, std::array{0u}) == Result::Applied, "a refused claim");

        for (int i = 0; i < 20; ++i)
            require(root.play->input("award-red", {.now = 2, .game = 2}) == Result::Applied, "an award after");

        for (std::uint32_t n = 1; n <= root.play->notices(); ++n)
            notices.push_back(*root.play->notice(n));

        before = root.play->state();
        beacon = root.beacon();
    }

    Root root(load, flash, false);
    auto& play = *root.play;
    require(play.replayed() == 321 - partial::RootPlay::snapshot_records,
            "only the records after the snapshot replayed");
    require(play.state() == before && play.notices() == 61 && play.applied(3) == 1 && play.applied(7) == 260 &&
                root.beacon() == beacon && root.notified.empty(),
            "the same root, its event count included, and nothing pushed again");

    // Notices before and after the snapshot are fetchable by number; the index before it is built on demand.
    require(notices.size() == 61 && play.notice(61) == notices[60] && play.notice(42) == notices[41], "after");

    for (std::uint32_t n = 1; n <= 61; ++n)
        require(play.notice(n) == notices[n - 1], "every notice reads back the same");

    require(!play.notice(62) && !play.notice(0), "no other");

    // The floor of the winning claim's read is in the snapshot: the table is empty, the read is still 12.
    const auto blue = *root.carrier->lvars().slot_of(points, 1);
    require(root.carrier->lvars().value(blue) == 0 && play.lvar(blue) == 12, "LVar floors survive in the snapshot");
    require(play.request(7, 260, 1, std::array{0u}) == Result::Duplicate &&
                play.request(3, 1, 1, std::array{1u}) == Result::Duplicate,
            "duplicates from before and after the snapshot");
    require(play.request(7, 261, 1, std::array{0u}) == Result::Applied, "and the next one applies");
}

/// Owner 3 sends 255 requests (claims for red, whose guard is false), so the next record is the 256th: a snapshot
/// follows it.
void fill_to_snapshot(Root& root) {
    for (std::uint32_t sequence = 1; sequence < partial::RootPlay::snapshot_records; ++sequence)
        require(root.play->request(3, sequence, 1, std::array{0u}) == Result::Applied, "a request");
}

void recovery(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // The request whose record triggers a snapshot is in the snapshot: after a restart its owner's sequence is known,
    // so a retransmission is a duplicate and the next one applies.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
            fill_to_snapshot(root);
            require(root.play->request(4, 1, 1, std::array{0u}) == Result::Applied, "the 32nd record");
        }

        Root root(load, flash, false);
        require(root.play->replayed() == 0, "boot starts at the snapshot");
        require(root.play->applied(4) == 1, "the snapshotting request survives a restart");
        require(root.play->request(4, 1, 1, std::array{0u}) == Result::Duplicate, "its retransmission is a duplicate");
        require(root.play->request(4, 2, 1, std::array{0u}) == Result::Applied, "and the next one applies");
    }

    // Likewise a root event: the snapshot counts it, so recovery seeds the next event as the live root would.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
            fill_to_snapshot(root);
            require(root.play->input("award-red", {.now = 1, .game = 1}) == Result::Applied, "the 32nd record");
        }

        Root root(load, flash, false);
        require(root.beacon() == 1 && root.play->notices() == 1 && root.notified.empty() && root.play->replayed() == 0,
                "the snapshot counts the event that triggered it");
    }

    // There is no device limit: owners, here 256 with the highest ids, take places as they first send, and the snapshot
    // of them all lets boot start from it.
    {
        esp_partition_t flash(128 * 4096);
        constexpr std::uint32_t devices = 256, first = tet::max_owner - devices + 1;
        partial::RootPlay::State state{};
        {
            Root root(load, flash, true);

            for (std::uint32_t owner = first; owner <= tet::max_owner; ++owner)
                require(root.play->request(owner, 1, 1, std::array{0u}) == Result::Applied, "each owner's request");

            require(root.play->request(first - 1, 1, 1, std::array{0u}) == Result::Applied,
                    "one owner more is welcome");
            require(root.play->request(first, 2, 1, std::array{0u}) == Result::Applied, "known owners go on");
            state = root.play->state();
        }

        Root root(load, flash, false);
        require(root.play->applied(tet::max_owner) == 1 && root.play->applied(first) == 2 &&
                    root.play->applied(first - 1) == 1 && root.play->state() == state,
                "every request survives a restart");
        require(root.play->replayed() == 258 - partial::RootPlay::snapshot_records, "from the snapshot of 256 owners");
    }

    // A snapshot that outgrows one journal record (about 1,360 owners on 4 KiB sectors) stops the root: the journal
    // keeps every record before it, and nothing more is acknowledged.
    {
        esp_partition_t flash(64 * 4096);
        Root root(load, flash, true);
        std::uint32_t owner = 200;

        while (root.play->request(owner, 1, 1, std::array{0u}) == Result::Applied)
            ++owner;

        const auto owners = owner - 200;
        root.drain_acks();
        std::cout << "root snapshot outgrew a record at " << owners << " owners\n";
        require(root.play->oversized() && root.play->full() && owners % partial::RootPlay::snapshot_records == 0 &&
                    owners > 1000 && owners < 2000,
                "the snapshot outgrew a record");
        require(root.play->request(owner, 1, 1, std::array{0u}) == Result::Full &&
                    root.play->request(200, 1, 1, std::array{0u}) == Result::Duplicate && root.acks.empty(),
                "the root acknowledges nothing more, not even duplicates");
    }

    // A record holds whether its request applied, so replay notices any other outcome, even one that emits nothing:
    // here a claim journaled as applied whose guard is false over the blue points it read.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
        }
        {
            DeviceJournal journal(&flash);
            const partial::RootRecord forged{
                .owner = 3, .sequence = 1, .code = 1, .words = {1}, .reads = {{.slot = 2}}, .applied = true};
            require(journal.append(*forged.encode()).has_value(), "a forged record");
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
    require(root.play->full() && sequence > 10, "the journal fills, and the root says so");
    require(root.play->request(3, sequence, 1, std::array{0u}) == Result::Full &&
                root.play->request(3, 1, 1, std::array{0u}) == Result::Duplicate && root.acks.empty(),
            "a full root acknowledges nothing, not even duplicates");
}

/// How many requests one run holds on the firmware's journal partition (576 KiB): 20 devices' claims, round robin.
void capacity(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(0x90000);
    Root root(load, flash, true);
    std::uint32_t applied = 0;

    for (std::uint32_t sequence = 1;; ++sequence) {
        bool full = false;

        for (std::uint32_t owner = 3; owner < 23 && !full; ++owner) {
            full = root.play->request(owner, sequence, 1, std::array{0u}) != Result::Applied;
            applied += !full;
        }

        root.drain_acks();

        if (full)
            break;
    }

    std::cout << "root capacity: " << applied << " requests from 20 devices in one run of a 576 KiB journal\n";
    require(root.play->full() && applied >= 10'000, "at least 10,000 requests");
}

void ack_batch() {
    tet::AckBatch acks;
    acks.open(9);

    static_assert(tet::AckFrame::max_owners == 205);

    for (std::uint32_t owner = 1; owner <= tet::AckFrame::max_owners + 5; ++owner)
        acks.add(owner, owner);

    acks.add(1, 5);
    acks.add(1, 3);
    bool nearby = true;
    const auto first = tet::AckFrame::read(*sent(acks, 0, &nearby));
    require(!nearby && first && first->count == tet::AckFrame::max_owners && first->acked[0].sequence == 5,
            "by Flood, 205 owners, the highest sequence each");
    const auto second = tet::AckFrame::read(*sent(acks, 0));
    require(second && second->count == 5 && !sent(acks, 0), "the rest, then nothing");

    // An owner no ack frame can carry is not batched, so it cannot stall the batch.
    acks.add(0, 1);
    acks.add(tet::max_owner + 1, 1);
    require(acks.empty() && !sent(acks, 0), "invalid owners are ignored");
}

/// A device's side of the feed: applies notices in order into a list.
struct Listener {
    std::vector<std::uint32_t> applied{};
    bool refuse = false;

    partial::NoticeFeed::Apply apply() {
        return [this](const partial::NoticeFeed::Notice& notice) {
            if (refuse)
                return false;

            applied.push_back(notice.number);
            return true;
        };
    }
};

struct Notes final : partial::NoticeFeed::Store {
    std::vector<partial::NoticeFeed::Notice> list;

    std::uint32_t count() const override {
        return static_cast<std::uint32_t>(list.size());
    }

    std::optional<partial::NoticeFeed::Notice> notice(std::uint32_t number) const override {
        return number && number <= list.size() ? std::optional(list[number - 1]) : std::nullopt;
    }

    void add(std::uint32_t data) {
        list.push_back({.number = count() + 1, .type = 2, .data = {7, data, 1}});
    }
};

partial::DataWords notification_words() {
    partial::DataWords out{};
    out.fill(partial::undeclared);
    out[1] = 1;
    out[2] = 3;
    return out;
}

void notice_feed() {
    std::uint64_t seed = 1;
    const auto random = [&seed] { return seed = seed * 6364136223846793005u + 1442695040888963407u; };
    Notes notes;
    partial::NoticeFeed root(random, notification_words());
    root.open_root(5, notes);
    Listener a_list, b_list;
    partial::NoticeFeed a(random, notification_words()), b(random, notification_words());
    a.open_device(5, 0, a_list.apply());
    b.open_device(5, 0, b_list.apply());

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

    require(a_list.applied == std::vector<std::uint32_t>{1} && a.head() == 3, "1 applied, 3 dropped, the head learned");

    // A fetches 2–3 from its neighbours; the root answers within 100 ms.
    const auto fetch = sent(a.fetcher(), 0);
    require(fetch && partial::FetchFrame::read(*fetch)->first == 2 && partial::FetchFrame::read(*fetch)->count == 2,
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
    partial::NoticeFeed c(random, notification_words());
    Listener c_list;
    c.open_device(5, 0, c_list.apply());
    c.learn_head(2);
    std::vector<std::uint64_t> times;

    for (std::uint64_t now = 0; now <= 30'000 && times.size() < 6; ++now) {
        if (sent(c.fetcher(), now))
            times.push_back(now);
    }

    require(times == std::vector<std::uint64_t>{0, 1000, 3000, 7000, 15'000, 23'000}, "fetch backoff");

    // A device that cannot apply a notice yet (its outbox full) keeps it unapplied and fetches it again later.
    Listener d_list{.refuse = true};
    partial::NoticeFeed d(random, notification_words());
    d.open_device(5, 0, d_list.apply());
    d.receive(*answer, 0);
    require(d.applied() == 0 && d.head() == 3 && sent(d.fetcher(), 0).has_value(), "refused, then fetched again");

    // The ring keeps about 1 KiB of the last notices applied: old ones are answered by the root only.
    partial::NoticeFeed e(random, notification_words());
    Listener e_list;
    e.open_device(5, 0, e_list.apply());

    for (std::uint32_t n = 1; n <= 200; ++n) {
        partial::NoticesFrame frame{.run = 5, .first = n};
        frame.notices.add(2, std::array{7u, 300'000u, 1u});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes));
        e.receive(bytes, 0);
    }

    const auto fetch_old = [&](std::uint32_t first) {
        const partial::FetchFrame frame{.run = 5, .first = first, .count = 1};
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes));
        e.receive(bytes, 0);
        const auto out = e.answering();
        sent(e, 1000);
        return out;
    };

    require(e.applied() == 200 && fetch_old(200) && !fetch_old(1), "the newest kept, the oldest gone");
}

/**
 * The register is the backstop for a lost push: a root and another device, both real `Device`s, wired by `share_head`
 * as a run wires them. The device misses the only push of the last notice and still applies it, having learned the head
 * from the root's register and fetched it.
 */
void head_backstop() {
    using bricks::tet::Device;
    std::uint64_t seed = 11;
    const auto random = [&seed] { return seed = seed * 6364136223846793005u + 1442695040888963407u; };
    esp_partition_t root_flash(16 * 4096), device_flash(16 * 4096);
    constexpr std::uint64_t root_mac = 0x100, device_mac = 0x200;
    Device root(&root_flash, root_mac, tet::frame_bytes, true, random, [](std::uint64_t) {});
    Device device(&device_flash, device_mac, tet::frame_bytes, false, random, [](std::uint64_t) {});
    root.poll(0);
    root.load_session(9, 1, 0);
    root.start(10);

    Notes notes;
    Listener listener;
    partial::NoticeFeed root_feed(random, notification_words()), device_feed(random, notification_words());
    root_feed.open_root(1, notes);
    device_feed.open_device(1, 0, listener.apply());

    bool missed = false;
    std::size_t fetches = 0;
    std::optional<std::uint64_t> learned_ms;
    Bytes buffer(tet::frame_bytes);
    const auto frame = [&](Airtime::Source& source, std::uint64_t now) -> std::optional<Bytes> {
        const auto sent = source.poll(now, buffer);
        return sent ? std::optional(Bytes(buffer.begin(), buffer.begin() + sent->bytes)) : std::nullopt;
    };

    for (std::uint64_t now = 20; now <= 30'000 && listener.applied.empty(); now += 20) {
        // The root's rule emitted notice 1, durable: RootPlay::on_notice hands it to the feed.
        if (now == 5'000) {
            notes.add(7);
            root_feed.push(1);
        }

        partial::share_head(root, root_feed, now);
        partial::share_head(device, device_feed, now);
        root.poll(now);
        device.poll(now);

        for (auto* source : std::array<Airtime::Source*, 3>{&root.commands(), &root.neighbours(), &root_feed}) {
            if (const auto bytes = frame(*source, now)) {
                // The device misses the one Flood push of notice 1.
                if (!missed && (*bytes)[0] == partial::NoticesFrame::tag) {
                    missed = true;
                    continue;
                }

                device.heard(now);
                device.receive(*bytes, now, root_mac);
                device_feed.receive(*bytes, now);
            }
        }

        if (!learned_ms && device_feed.head() == 1)
            learned_ms = now;

        for (auto* source :
             std::array<Airtime::Source*, 3>{&device.neighbours(), &device_feed.fetcher(), &device_feed}) {
            if (const auto bytes = frame(*source, now)) {
                fetches += (*bytes)[0] == partial::FetchFrame::tag;
                root.heard(now);
                root.receive(*bytes, now, device_mac);
                root_feed.receive(*bytes, now);
            }
        }
    }

    require(missed && root.head() == 1, "the push was lost; the root's register carries head 1");
    require(learned_ms && device.head() == 1, "the device learned the head from a register");
    require(fetches >= 1 && listener.applied == std::vector<std::uint32_t>{1}, "fetched and applied notice 1");
    std::cout << "a missed push caught up through the register head: head learned " << *learned_ms - 5'000
              << " ms after the notice\n";
}

/// A notice every 300 ms for 20 s: the register's Trickle is reset by a head difference at most once per 5 s, so it
/// does not stay at its fastest; every notice still arrives by push.
void head_bursts() {
    using bricks::tet::Device;
    std::uint64_t seed = 12;
    const auto random = [&seed] { return seed = seed * 6364136223846793005u + 1442695040888963407u; };
    esp_partition_t root_flash(16 * 4096), device_flash(16 * 4096);
    constexpr std::uint64_t root_mac = 0x100, device_mac = 0x200;
    Device root(&root_flash, root_mac, tet::frame_bytes, true, random, [](std::uint64_t) {});
    Device device(&device_flash, device_mac, tet::frame_bytes, false, random, [](std::uint64_t) {});
    root.poll(0);
    root.load_session(9, 1, 0);
    root.start(10);

    Notes notes;
    Listener listener;
    partial::NoticeFeed root_feed(random, notification_words()), device_feed(random, notification_words());
    root_feed.open_root(1, notes);
    device_feed.open_device(1, 0, listener.apply());

    std::uint32_t pushed = 0;
    std::size_t registers = 0;
    Bytes buffer(tet::frame_bytes);
    const auto frame = [&](Airtime::Source& source, std::uint64_t now) -> std::optional<Bytes> {
        const auto sent = source.poll(now, buffer);
        return sent ? std::optional(Bytes(buffer.begin(), buffer.begin() + sent->bytes)) : std::nullopt;
    };

    for (std::uint64_t now = 20; now <= 30'000; now += 20) {
        if (now >= 5'000 && now < 25'000 && now % 300 == 0) {
            notes.add(7);
            root_feed.push(++pushed);
        }

        partial::share_head(root, root_feed, now);
        partial::share_head(device, device_feed, now);
        root.poll(now);
        device.poll(now);
        const bool counted = now >= 5'000 && now < 25'000;

        for (auto* source : std::array<Airtime::Source*, 3>{&root.commands(), &root.neighbours(), &root_feed}) {
            if (const auto bytes = frame(*source, now)) {
                registers += counted && source == &root.neighbours();
                device.heard(now);
                device.receive(*bytes, now, root_mac);
                device_feed.receive(*bytes, now);
            }
        }

        for (auto* source :
             std::array<Airtime::Source*, 3>{&device.neighbours(), &device_feed.fetcher(), &device_feed}) {
            if (const auto bytes = frame(*source, now)) {
                registers += counted && source == &device.neighbours();
                root.heard(now);
                root.receive(*bytes, now, device_mac);
                root_feed.receive(*bytes, now);
            }
        }
    }

    std::cout << pushed << " notices in 20 s: " << registers << " register frames from two devices\n";
    require(pushed > 60 && listener.applied.size() == pushed, "every notice arrived");
    require(registers <= 60, "registers stay near one a second per device (237 when every notice reset the Trickle)");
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
    require(argc == 2, "usage: partial_root_tests <package-v4-partial-golden.hex>");
    root_records();
    ack_batch();
    notice_feed();
    register_head();
    head_backstop();
    head_bursts();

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
    snapshots(load);
    full_root(load);
    capacity(load);
    recovery(load);
    std::cout << "partial root records, root play, acks, notice feed and register head passed\n";
}
