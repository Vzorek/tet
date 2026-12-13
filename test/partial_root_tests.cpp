// The root's side of games with a partial root: its journal records, RootPlay on the device journal, AckBatch, and the
// session's timeline (the register's entries, their spread and order, its budget), on the golden package
// (docs/architecture.md, steps 6 and 6b; docs/sessions.md).

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/radio/ack_batch.hpp"
#include "bricks/tet/device.hpp"
#include "bricks/tet/partial/timeline_events.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/root_records.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/session_control.hpp"
#include "support/payloads.hpp"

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

/// Record layouts without a package: request and event 1 carry a u8; timeline event 2 a u8, a u16 and a u8, 3 a u8.
struct Layouts {
    using Entry = bayou::SessionGame::Entry;

    std::optional<std::size_t> record_bytes(Entry, std::uint32_t code) const {
        return code == 1 ? std::optional<std::size_t>(1) : std::nullopt;
    }

    std::optional<std::size_t> data_bytes(Entry entry, std::uint32_t type) const {
        return entry == Entry::Request ? record_bytes(entry, type)
               : type == 2             ? std::optional<std::size_t>(4)
               : type == 3             ? std::optional<std::size_t>(1)
                                       : std::nullopt;
    }
};

void root_records() {
    // A request that emitted, a root event, and a snapshot round-trip, their values at their widths.
    const Layouts game;
    partial::RootRecord request{.owner = tet::max_device_id,
                                .sequence = partial::max_request_sequence,
                                .code = 1,
                                .values = {1},
                                .reads = {{.slot = 2, .value = 12}},
                                .applied = true,
                                .timeline_events = 40};
    request.emitted = partial::TimelineEvent{.number = 40, .type = 2, .data = tet::test::bytes({{7, 1}, {300, 2}, {1, 1}})};
    const auto bytes = *request.encode();
    require(bytes.size() == 1 + 6 + 2 + 1 + 1 + 1 + (1 + 4) + 2 + 1 + 1 + 4, "a request record at its widths");
    const auto back = partial::RootRecord::decode(bytes, game);
    require(partial::RootRecord::is(bytes) && back.owner == request.owner && back.sequence == request.sequence &&
                back.values == request.values && back.reads == request.reads && back.applied &&
                back.emitted == request.emitted,
            "a request record");

    const partial::RootRecord event{
        .kind = partial::RootRecord::event_kind, .made = 70'000, .code = 1, .values = {1}, .applied = true, .timeline_events = 40};
    const auto decoded = partial::RootRecord::decode(*event.encode(), game);
    require(decoded.kind == event.kind && decoded.made == 70'000 && decoded.code == 1 && !decoded.emitted && decoded.timeline_events == 40,
            "an event");

    // A timeline event the timeline refused keeps its data, has no number and does not count.
    auto unpushed = event;
    unpushed.emitted = partial::TimelineEvent{.type = 3, .data = {5}};
    unpushed.refused = true;
    const auto kept = partial::RootRecord::decode(*unpushed.encode(), game);
    require(kept.refused && kept.emitted == unpushed.emitted && kept.emitted->number == 0 && !kept.pushed() &&
                kept.timeline_events == 40,
            "a refused timeline event");

    const partial::RootSnapshot snapshot{
        .state = {0, 5, 0}, .owners = {{3, 9}}, .floors = {{2, 40}}, .timeline_events = 40, .events = 4, .refused = 2};
    const auto image = partial::RootSnapshot::decode(*snapshot.encode());
    require(image.state == snapshot.state && image.owners == snapshot.owners && image.floors == snapshot.floors &&
                image.timeline_events == 40 && image.events == 4 && image.refused == 2,
            "a snapshot");

    // A corrupt owner count is refused before anything is allocated for it.
    const Bytes corrupt{partial::RootSnapshot::kind, 0xff, 0xff, 0x1f, 0, 0, 0};
    bool refused = false;

    try {
        partial::RootSnapshot::decode(corrupt);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "a snapshot claiming 65,535 owners");

    // Encoding never throws: a record past its bounds has no bytes; one with values its layout does not have reads
    // back as malformed.
    auto late = request;
    late.sequence = partial::max_request_sequence + 1;
    require(!late.encode(), "a sequence past its u16");
    partial::RootRecord huge{.code = 1, .values = {1, 1}};
    refused = false;

    try {
        partial::RootRecord::decode(*huge.encode(), game);
    } catch (const std::runtime_error&) {
        refused = true;
    }

    require(refused, "values past the layout's");
}

constexpr std::uint32_t best = 131074, points = 131075;
enum Word : std::size_t { Open, RefereeRed, RefereeBlue };

const std::array slots{
    partial::LvarTable::Slot{.code = best, .key = 0, .kind = bayou::LvarKind::Max, .max = 300},
    partial::LvarTable::Slot{.code = points, .key = 0, .kind = bayou::LvarKind::Counter},
    partial::LvarTable::Slot{.code = points, .key = 1, .kind = bayou::LvarKind::Counter},
};

struct Setup final {};

/// The root, its carrier, acks and play over a device journal that outlives restarts; the root is owner 1.
struct Root {
    std::unique_ptr<bayou::SessionGame> game;
    Setup setup;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    tet::AckBatch acks;
    std::unique_ptr<partial::RootPlay> play;
    std::vector<std::uint32_t> pushed;

    Root(const std::function<std::unique_ptr<bayou::SessionGame>()>& load, esp_partition_t& flash, bool fresh) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_session(Bytes{1}), "a session starts");

        // The root advertises, as if a class heard it, so its frames show its sequence.
        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{5}; }, slots,
                                                          partial::StateCarrier::Plan{.advertise_ms = 5000});
        play = std::make_unique<partial::RootPlay>(*game, *journal, *carrier, acks);
        play->on_timeline_event = [this](const partial::TimelineEvent& timeline_event) {
            pushed.push_back(timeline_event.number);
        };
        play->open(5, 1);
    }

    /// Owner `from`'s blue points, as heard from a device.
    void hear(std::uint32_t from, std::uint32_t blue) {
        partial::StateFrame frame{.session = 5, .owner = from, .sequence = 1};
        frame.add(partial::StateFrame::Component{.owner = from, .slot = 2, .value = blue});
        Bytes bytes(tet::frame_bytes);
        bytes.resize(*frame.write(bytes, carrier->lvars().widths()));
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
        return partial::StateFrame::read(*bytes, carrier->lvars().widths())->sequence;
    }
};

using Acks = std::vector<tet::AckFrame::Acked>;

void root_play(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    partial::RootPlay::State before{};
    {
        Root root(load, flash, true);
        auto& play = *root.play;
        require(play.value(Open) == 1 && play.timeline_events() == 0, "a fresh root");
        require(play.request_bytes(1) == 1u && !play.request_bytes(2), "claim takes one value");

        // Two devices claim the blue win at once: the first wins, the second's guard is false but consumes its
        // sequence.
        root.hear(3, 12);
        require(play.request(3, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied, "the first claim");
        require(play.request(4, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied, "the second, journaled though refused");
        require(play.value(Open) == 0 && play.timeline_events() == 1 && root.pushed == std::vector<std::uint32_t>{1},
                "exactly one won");
        require(play.timeline_event(1)->data == tet::test::bytes({{7, 2}, {300, 2}, {1, 1}}), "won with its data");
        require(root.drain_acks() == Acks{{.owner = 3, .sequence = 1}, {.owner = 4, .sequence = 1}},
                "both acknowledged after their records");

        // Duplicates are acknowledged again; a gap drops the rest; data out of range are journaled as refused.
        require(play.request(3, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Duplicate &&
                    root.drain_acks() == Acks{{.owner = 3, .sequence = 1}},
                "a duplicate is acknowledged again");
        require(play.request(3, 3, 1, std::array<std::uint8_t, 1>{1}) == Result::Gap && play.applied(3) == 1, "a gap");
        require(play.request(0, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Refused &&
                    play.request(tet::max_device_id + 1, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Refused && root.acks.empty(),
                "an owner no ack can carry is refused");
        require(play.request(5, 1, 1, std::array<std::uint8_t, 1>{2}) == Result::Applied && play.applied(5) == 1 &&
                    play.timeline_events() == 1,
                "out-of-range data consume the sequence and do nothing");

        // A request frame: in order, stopping at a gap.
        partial::RequestFrame frame{.session = 5, .owner = 6, .first = 1};
        frame.requests.add(1, std::array<std::uint8_t, 1>{0});
        frame.requests.add(1, std::array<std::uint8_t, 1>{1});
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
        require(play.value(RefereeRed) == 5 && play.timeline_events() == 2 && root.pushed.back() == 2, "bonus");
        require(play.input("nothing", {.now = 2, .game = 2}) == Result::Ignored, "the device adapter ignores it");
        const auto red = *root.carrier->lvars().slot_of(points, 0);
        require(root.carrier->lvars().value(red) == 5, "the root's component joins its table");
        before = play.state();
    }

    // A restart replays the session (no snapshot yet) to the same root; LVar reads never decrease, as the floors hold what
    // records read even though the restarted table is empty.
    Root root(load, flash, false);
    auto& play = *root.play;
    require(play.state() == before && play.timeline_events() == 2 && play.applied(3) == 1 && play.applied(6) == 2,
            "the same root after a restart");
    require(root.pushed.empty(), "replay does not push its timeline events again");
    require(play.timeline_event(1)->data == tet::test::bytes({{7, 2}, {300, 2}, {1, 1}}) && play.timeline_event(2)->data == Bytes{0},
            "timeline events read back");
    const auto blue = *root.carrier->lvars().slot_of(points, 1);
    require(root.carrier->lvars().value(blue) == 0 && play.lvar(blue) == 12,
            "the winning claim read 12 blue points; the empty table reads no less");
    require(play.request(4, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Duplicate, "a duplicate after a restart");
    require(play.request(7, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied && play.timeline_events() == 2, "still closed");
}

void snapshots(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // A claim for blue reads 12 and wins (timeline event 1); 40 awards for red (timeline events 2–41); 260 refused
    // claims of owner 7. The 256th record is followed by a snapshot; 20 more awards (timeline events 42–61) come after
    // it.
    esp_partition_t flash(64 * 4096);
    std::vector<partial::TimelineEvent> timeline_events;
    partial::RootPlay::State before{};
    std::uint32_t beacon = 0;
    {
        Root root(load, flash, true);
        root.hear(3, 12);
        require(root.play->request(3, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied && root.play->timeline_events() == 1,
                "won");

        for (int i = 0; i < 40; ++i)
            require(root.play->input("award-red", {.now = 1, .game = 1}) == Result::Applied, "an award");

        for (std::uint32_t sequence = 1; sequence <= 260; ++sequence)
            require(root.play->request(7, sequence, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "a refused claim");

        for (int i = 0; i < 20; ++i)
            require(root.play->input("award-red", {.now = 2, .game = 2}) == Result::Applied, "an award after");

        for (std::uint32_t n = 1; n <= root.play->timeline_events(); ++n)
            timeline_events.push_back(*root.play->timeline_event(n));

        before = root.play->state();
        beacon = root.beacon();
    }

    Root root(load, flash, false);
    auto& play = *root.play;
    require(play.replayed() == 321 - partial::RootPlay::snapshot_records,
            "only the records after the snapshot replayed");
    require(play.state() == before && play.timeline_events() == 61 && play.applied(3) == 1 && play.applied(7) == 260 &&
                root.beacon() == beacon && root.pushed.empty(),
            "the same root, its event count included, and nothing pushed again");

    // Timeline events before and after the snapshot are fetchable by number; the index before it is built on demand.
    require(timeline_events.size() == 61 && play.timeline_event(61) == timeline_events[60] &&
                play.timeline_event(42) == timeline_events[41],
            "after");

    // The index leads to event 33, 260 claims before event 42: going over those one by one held a board up for seconds.
    flash.reads = 0;
    require(play.timeline_event(42) == timeline_events[41] && flash.reads < 50, "and cheap to fetch");

    for (std::uint32_t n = 1; n <= 61; ++n)
        require(play.timeline_event(n) == timeline_events[n - 1], "every timeline event reads back the same");

    require(!play.timeline_event(62) && !play.timeline_event(0), "no other");

    // The floor of the winning claim's read is in the snapshot: the table is empty, the read is still 12.
    const auto blue = *root.carrier->lvars().slot_of(points, 1);
    require(root.carrier->lvars().value(blue) == 0 && play.lvar(blue) == 12, "LVar floors survive in the snapshot");
    require(play.request(7, 260, 1, std::array<std::uint8_t, 1>{0}) == Result::Duplicate &&
                play.request(3, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Duplicate,
            "duplicates from before and after the snapshot");
    require(play.request(7, 261, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "and the next one applies");
}

/// A timeline event the timeline cannot take is refused alone: its record is journaled marked refused, the rule's
/// effects apply and the request is acknowledged, nothing is pushed, and the count of pushed timeline events stays the
/// timeline's. Replay refuses it again from the record, without asking the timeline; the next that fits is numbered
/// next.
void refused_timeline_events(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(64 * 4096);
    partial::RootPlay::State before{};
    {
        Root root(load, flash, true);
        auto& play = *root.play;
        bool room = true;
        play.fits = [&](const partial::TimelineEvent&) { return room; };
        root.hear(3, 12);
        require(play.request(3, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied && play.timeline_events() == 1, "won, pushed");
        root.drain_acks();

        room = false;
        require(play.input("award-red", {.now = 1, .game = 1}) == Result::Applied, "an award whose bonus is refused");
        require(play.value(RefereeRed) == 5 && play.timeline_events() == 1 && play.refused() == 1 &&
                    root.pushed == std::vector<std::uint32_t>{1},
                "the award applies; its timeline event is neither numbered nor pushed");
        require(play.request(4, 1, 1, std::array<std::uint8_t, 1>{1}) == Result::Applied &&
                    root.drain_acks() == Acks{{.owner = 4, .sequence = 1}},
                "requests are still applied and acknowledged");

        room = true;
        require(play.input("award-red", {.now = 2, .game = 2}) == Result::Applied && play.timeline_events() == 2 &&
                    root.pushed.back() == 2 && play.refused() == 1,
                "the next that fits is numbered next");
        require(play.timeline_event(1)->data == tet::test::bytes({{7, 2}, {300, 2}, {1, 1}}) && play.timeline_event(2)->data == Bytes{0} &&
                    !play.timeline_event(3),
                "only pushed timeline events read back");
        before = play.state();
    }

    Root root(load, flash, false);
    root.play->fits = [](const partial::TimelineEvent&) { return true; };
    require(root.play->state() == before && root.play->timeline_events() == 2 && root.play->refused() == 1 &&
                root.pushed.empty(),
            "replay refuses the same timeline event again from its record, though the timeline would take it now");
    require(root.play->timeline_event(2)->data == Bytes{0}, "and numbers the same");
}

/// Owner 3 sends 255 requests (claims for red, whose guard is false), so the next record is the 256th: a snapshot
/// follows it.
void fill_to_snapshot(Root& root) {
    for (std::uint32_t sequence = 1; sequence < partial::RootPlay::snapshot_records; ++sequence)
        require(root.play->request(3, sequence, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "a request");
}

void recovery(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    // The request whose record triggers a snapshot is in the snapshot: after a restart its owner's sequence is known,
    // so a retransmission is a duplicate and the next one applies.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
            fill_to_snapshot(root);
            require(root.play->request(4, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "the 32nd record");
        }

        Root root(load, flash, false);
        require(root.play->replayed() == 0, "boot starts at the snapshot");
        require(root.play->applied(4) == 1, "the snapshotting request survives a restart");
        require(root.play->request(4, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Duplicate, "its retransmission is a duplicate");
        require(root.play->request(4, 2, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "and the next one applies");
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
        require(root.beacon() == 1 && root.play->timeline_events() == 1 && root.pushed.empty() &&
                    root.play->replayed() == 0,
                "the snapshot counts the event that triggered it");
    }

    // There is no device limit: owners, here 256 with the highest ids, take places as they first send, and the snapshot
    // of them all lets boot start from it.
    {
        esp_partition_t flash(128 * 4096);
        constexpr tet::DeviceId devices = 256, first = tet::max_device_id - devices + 1;
        partial::RootPlay::State state{};
        {
            Root root(load, flash, true);

            for (tet::DeviceId owner = first; owner <= tet::max_device_id; ++owner)
                require(root.play->request(owner, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "each owner's request");

            require(root.play->request(first - 1, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied,
                    "one owner more is welcome");
            require(root.play->request(first, 2, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied, "known owners go on");
            state = root.play->state();
        }

        Root root(load, flash, false);
        require(root.play->applied(tet::max_device_id) == 1 && root.play->applied(first) == 2 &&
                    root.play->applied(first - 1) == 1 && root.play->state() == state,
                "every request survives a restart");
        require(root.play->replayed() == 258 - partial::RootPlay::snapshot_records, "from the snapshot of 256 owners");
    }

    // A snapshot that outgrows one journal record (about 500 devices, 8 B each) stops the root: the
    // journal keeps every record before it, and nothing more is acknowledged.
    {
        esp_partition_t flash(64 * 4096);
        Root root(load, flash, true);
        std::uint32_t owner = 200;

        while (root.play->request(owner, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied)
            ++owner;

        const auto owners = owner - 200;
        root.drain_acks();
        std::cout << "root snapshot outgrew a record at " << owners << " owners\n";
        require(root.play->oversized() && root.play->full() && owners % partial::RootPlay::snapshot_records == 0 &&
                    owners > 500 && owners < 1000,
                "the snapshot outgrew a record");
        require(root.play->request(owner, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Full &&
                    root.play->request(200, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Duplicate && root.acks.empty(),
                "the root acknowledges nothing more, not even duplicates");
    }

    // A record holds whether its request applied, so replay timeline events any other outcome, even one that emits
    // nothing: here a claim journaled as applied whose guard is false over the blue points it read.
    {
        esp_partition_t flash(64 * 4096);
        {
            Root root(load, flash, true);
        }
        {
            DeviceJournal journal(&flash);
            const partial::RootRecord forged{
                .owner = 3, .sequence = 1, .code = 1, .values = {1}, .reads = {{.slot = 2}}, .applied = true};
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

    while (root.play->request(3, sequence, 1, std::array<std::uint8_t, 1>{0}) == Result::Applied)
        ++sequence;

    root.drain_acks();
    require(root.play->full() && sequence > 10, "the journal fills, and the root says so");
    require(root.play->request(3, sequence, 1, std::array<std::uint8_t, 1>{0}) == Result::Full &&
                root.play->request(3, 1, 1, std::array<std::uint8_t, 1>{0}) == Result::Duplicate && root.acks.empty(),
            "a full root acknowledges nothing, not even duplicates");
}

/// How many requests one session holds on the firmware's journal partition (576 KiB): 20 devices' claims, round robin.
void capacity(const std::function<std::unique_ptr<bayou::SessionGame>()>& load) {
    esp_partition_t flash(0x90000);
    Root root(load, flash, true);
    std::uint32_t applied = 0;

    for (std::uint32_t sequence = 1;; ++sequence) {
        bool full = false;

        for (std::uint32_t owner = 3; owner < 23 && !full; ++owner) {
            full = root.play->request(owner, sequence, 1, std::array<std::uint8_t, 1>{0}) != Result::Applied;
            applied += !full;
        }

        root.drain_acks();

        if (full)
            break;
    }

    std::cout << "root capacity: " << applied << " requests from 20 devices in one session of a 576 KiB journal\n";
    require(root.play->full() && applied >= 10'000, "at least 10,000 requests");
}

void ack_batch() {
    tet::AckBatch acks;
    acks.open(9);

    // A 6-byte id, the owner number and the sequence: 16 bytes an entry at worst.
    static_assert(tet::AckFrame::max_owners == 90);

    for (std::uint32_t owner = 1; owner <= tet::AckFrame::max_owners + 5; ++owner)
        acks.add(owner, owner);

    acks.add(1, 5);
    acks.add(1, 3);
    bool nearby = true;
    const auto first = tet::AckFrame::read(*sent(acks, 0, &nearby));
    require(!nearby && first && first->count == tet::AckFrame::max_owners && first->acked[0].sequence == 5,
            "by Flood, 90 devices, the highest sequence each");
    const auto second = tet::AckFrame::read(*sent(acks, 0));
    require(second && second->count == 5 && !sent(acks, 0), "the rest, then nothing");

    // An id no ack frame can carry is not batched, so it cannot stall the batch.
    acks.add(0, 1);
    acks.add(tet::max_device_id + 1, 1);
    require(acks.empty() && !sent(acks, 0), "invalid owners are ignored");

    // A newer admission's ack takes the place of an older one's; an older one's then changes nothing.
    acks.add(7, 20, 3);
    acks.add(7, 2, 5);
    acks.add(7, 30, 3);
    const auto readmitted = tet::AckFrame::read(*sent(acks, 0));
    require(readmitted && readmitted->count == 1 && readmitted->acked[0].epoch == 5 && readmitted->acked[0].sequence == 2,
            "the latest owner number's sequence");
}

/// Timeline event 1 carries a u8, 2 a u8, a u16 and a u32.
std::optional<std::size_t> timeline_event_bytes(std::uint8_t type) {
    return type == 1 ? std::optional<std::size_t>(1) : type == 2 ? std::optional<std::size_t>(7) : std::nullopt;
}

/// Timeline event 2's data 7, 300 and 70,000 at their widths, little endian.
const Bytes won_args{7, 44, 1, 112, 17, 1, 0};

using bricks::tet::Register;
using bricks::tet::RegisterPacket;
using bricks::tet::Timeline;
using bricks::tet::TimelineEntry;

bool refused(std::span<const std::uint8_t> bytes) {
    try {
        bricks::tet::decode_register_packet(bytes);
    } catch (const std::exception&) {
        return true;
    }

    return false;
}

/// A register whose timeline is a start at 1,000 and `events` game events of type 2 with three arguments, one a second.
Register with_events(std::size_t events) {
    Register state{.seq = 3, .session = 4, .root = 0x100, .game = 9};
    auto& timeline = state.timeline;
    timeline._entries.push_back({.type = TimelineEntry::start, .time = 1'000});

    for (std::size_t i = 0; i < events; ++i)
        timeline._entries.push_back({.type = 2, .time = 2'000 + i * 1'000, .args = won_args});

    return state;
}

/// The register's wire format: entries round-trip in order, sizes for 0, 10 and 50 game events, a full timeline is
/// one datagram, and malformed timelines are refused.
void register_timeline() {
    auto state = with_events(2);
    state.timeline._entries.push_back({.type = TimelineEntry::pause, .time = 3'000});
    state.timeline._entries.push_back({.type = 1, .time = 3'000, .args = {5}});
    state.timeline._entries.push_back({.type = TimelineEntry::start, .time = 4'500});
    const auto bytes = bricks::tet::encode(RegisterPacket{.state = state, .time = 50});
    const auto back = bricks::tet::decode_register_packet(bytes);
    require(back.state == state && back.time == 50, "a timeline with pauses and game events round-trips");
    require(bytes.size() == tet::register_header_bytes + 1 + 8 + state.timeline.bytes(), "the entries take what bytes() says");
    require(state.timeline.game_events() == 3 && state.timeline.boundaries() == 3 && state.timeline.running(),
            "events and boundaries are counted apart");
    require(state.timeline.elapsed(3'000) == 2'000 && state.timeline.elapsed(5'000) == 2'500,
            "game time stops at the pause");

    for (const std::size_t events : {0u, 10u, 50u}) {
        const auto size = bricks::tet::encode(RegisterPacket{.state = with_events(events), .time = 50}).size();
        std::cout << "register with " << events << " timeline events (3 arguments each): " << size << " B\n";
    }

    require(bricks::tet::encode(RegisterPacket{.state = with_events(10), .time = 50}).size() == tet::register_header_bytes + 1 + 3 + 10 * 11 + 8,
            "ten events take 11 bytes each: type, a second's difference (2), the byte count and 1 + 2 + 4 bytes of "
            "arguments at their widths");

    // A timeline filled to its capacity is one datagram; one byte more is refused. An event at the same time takes its type, a difference of 0, the byte count and its
    // argument bytes: of six, so that over 127 entries take two bytes of the count, as the capacity assumes.
    Register full = with_events(0);

    while (full.timeline.bytes() < Timeline::capacity) {
        const auto left = Timeline::capacity - full.timeline.bytes();
        auto size = std::min<std::size_t>(6, left - 3);

        if (const auto after = left - 3 - size; after == 1 || after == 2)
            size -= 3;

        full.timeline._entries.push_back({.type = 1, .time = 1'000, .args = Bytes(size, 0xff)});
    }

    const auto widest = bricks::tet::encode(RegisterPacket{.state = full, .time = 1});
    require(full.timeline.bytes() == Timeline::capacity && widest.size() == RegisterPacket::max_bytes &&
                widest.size() == tet::frame_bytes,
            "a full timeline fills one datagram");
    require(bricks::tet::decode_register_packet(widest).state == full, "and decodes");
    full.timeline._entries.push_back({.type = 1, .time = 1'000, .args = {}});
    require(refused(bricks::tet::encode(RegisterPacket{.state = full, .time = 1})), "past the capacity it is refused");

    // Out of order, a pause first, an undefined type, a pause while paused, a non-canonical varint. A start or
    // pause has no argument count on the wire, so it cannot carry arguments.
    const auto bad = [&](auto change) {
        auto copy = state;
        change(copy.timeline._entries);
        return refused(bricks::tet::encode(RegisterPacket{.state = copy, .time = 1}));
    };
    require(bad([](auto& events) { events.insert(events.begin(), {.type = TimelineEntry::pause, .time = 500}); }),
            "a pause before the first start is refused");
    require(bad([](auto& events) { events[1].time = 500; }), "a time before the one before is refused");
    require(bad([](auto& events) { events[1].type = 0; }), "type 0 is refused");
    require(bad([](auto& events) { events[5].type = TimelineEntry::pause; }), "a pause while paused is refused");
    auto padded = bricks::tet::encode(RegisterPacket{.state = with_events(0), .time = 1});
    padded[tet::register_header_bytes] = 0x81; // The count as 0x81 0x00: not canonical.
    padded.insert(padded.begin() + tet::register_header_bytes + 1, 0x00);
    require(refused(padded), "a non-canonical varint is refused");
}

/// Provisioning is a pair of timeline entries in a pause (docs/sessions.md): they round-trip, stop no clock, are no game
/// events, and each begins a phase of their own; one in a running session, two begins in a row, or a start inside it
/// are refused.
void timeline_provisioning() {
    auto state = with_events(1);
    auto& timeline = state.timeline;
    timeline.toggle(3'000);
    const auto paused = timeline.phase();
    timeline.provision(true, 3'500);
    require(timeline.provisioning() && !timeline.running() && timeline.phase() == paused + 1,
            "provisioning begins in the pause, a phase of its own");
    state.timeline._entries.push_back({.type = 1, .time = 3'600, .args = {5}});
    timeline.provision(false, 4'000);
    timeline.toggle(4'000);
    require(!timeline.provisioning() && timeline.running() && timeline.game_events() == 2 &&
                timeline.boundaries() == 3 && timeline.phase() == paused + 3,
            "it ends in the pause, and the game starts after it");
    require(timeline.elapsed(5'000) == 3'000, "game time stands while provisioning, as in any pause");
    const auto back = bricks::tet::decode_register_packet(bricks::tet::encode(RegisterPacket{.state = state, .time = 9}));
    require(back.state == state && back.state.timeline.bytes() == timeline.bytes(), "it round-trips, without arguments");

    const auto throws = [](auto run) {
        try {
            run();
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };
    require(throws([&] { timeline.provision(true, 6'000); }), "not while running");
    timeline.toggle(6'000);
    timeline.provision(true, 6'000);
    require(throws([&] { timeline.provision(true, 6'100); }), "not twice");

    const auto bad = [&](auto change) {
        auto copy = state;
        change(copy.timeline._entries);
        return refused(bricks::tet::encode(RegisterPacket{.state = copy, .time = 1}));
    };
    require(bad([](auto& events) { events.push_back({.type = TimelineEntry::start, .time = 7'000}); }),
            "a start inside provisioning is refused");
    require(bad([](auto& events) { events.push_back({.type = TimelineEntry::provision, .time = 7'000}); }),
            "a second begin is refused");
    require(bad([](auto& events) {
                events.pop_back();
                events.pop_back();
                events.push_back({.type = TimelineEntry::provision, .time = 7'000});
            }),
            "a begin while running is refused");
}

/// A device's side: applies the timeline's game events into a list, with their game times.
struct Listener {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> applied{}; ///< Number and game time.
    bool refuse = false;

    partial::TimelineEvents::Apply apply() {
        return [this](const partial::TimelineEvent& timeline_event, std::uint32_t game_time) {
            if (refuse)
                return false;

            applied.emplace_back(timeline_event.number, game_time);
            return true;
        };
    }
};

/// Two real `Device`s, wired as a session wires them: the root pushes timeline events and pauses, the other device stores
/// and passes on the register, and its `TimelineEvents` apply the events in order, at the game time of their place.
struct Pair {
    std::uint64_t seed = 11;
    std::function<std::uint64_t()> random = [this] { return seed = seed * 6364136223846793005u + 1442695040888963407u; };
    esp_partition_t root_flash{64 * 4096}, device_flash{64 * 4096};
    static constexpr std::uint64_t root_mac = 0x100, device_mac = 0x200;
    tet::Device root{&root_flash, root_mac, tet::frame_bytes, true, random, [](const tet::Register&) {}};
    tet::Device device{&device_flash, device_mac, tet::frame_bytes, false, random, [](const tet::Register&) {}};
    std::size_t lost = 0; ///< Frames from the root to drop, the next ones.
    std::size_t frames = 0;
    Bytes buffer = Bytes(tet::frame_bytes);

    std::optional<Bytes> frame(Airtime::Source& source, std::uint64_t now) {
        const auto sent = source.poll(now, buffer);
        return sent ? std::optional(Bytes(buffer.begin(), buffer.begin() + sent->bytes)) : std::nullopt;
    }

    void step(std::uint64_t now) {
        root.poll(now);
        device.poll(now);

        for (auto* source : std::array<Airtime::Source*, 2>{&root.commands(), &root.neighbours()}) {
            if (const auto bytes = frame(*source, now)) {
                ++frames;

                if (lost) {
                    --lost;
                    continue;
                }

                device.heard(now);
                device.receive(*bytes, now, root_mac);
            }
        }

        if (const auto bytes = frame(device.neighbours(), now)) {
            root.heard(now);
            root.receive(*bytes, now, device_mac);
        }
    }
};

/// Pushes spread by seq like any command: a lost push arrives with the next register; events and pauses keep their
/// order on every device; a replay from the start meets the same events at the same game times.
void timeline_flood() {
    Pair pair;
    auto& root = pair.root;
    root.poll(0);
    root.begin_session(9, 1, 0, tet::RootType::Partial, 0);
    root.start(10);
    const auto& args = won_args;
    std::uint64_t now = 20;

    for (; now < 2'000; now += 20)
        pair.step(now);

    // An event (its push lost), a pause, an event while paused (the root's organizer events run then), then a resume
    // and one more event at once.
    const auto run = [&](std::uint64_t ms) {
        for (const auto end = now + ms; now < end; now += 20)
            pair.step(now);
    };
    pair.lost = 1;
    require(root.push(2, args, now), "the root pushes a timeline event");
    run(1'000);
    root.pause(now);
    run(2'000);
    require(root.push(1, Bytes{4}, now), "an event while paused");
    run(2'000);
    root.start(now);
    require(root.push(1, Bytes{9}, now), "and one right after the resume");
    const auto seq = root.state().seq;

    for (const auto end = now + 10'000; now < end; now += 20)
        pair.step(now);

    const auto& timeline = pair.device.state().timeline;
    require(seq == 7 && pair.device.state() == root.state(), "the device holds the root's register, lost push included");
    require(timeline.game_events() == 3 && timeline.boundaries() == 3, "three events, a start, a pause, a resume");

    Listener listener;
    partial::TimelineEvents events;
    events.open(0, timeline_event_bytes, listener.apply());
    events.poll(timeline);
    require(listener.applied.size() == 3 && listener.applied[0].first == 1 && listener.applied[2].first == 3,
            "applied in order");
    require(listener.applied[1].second == listener.applied[2].second &&
                listener.applied[0].second + 1'000 == listener.applied[1].second,
            "game time stands still from the pause to the resume, so both events after the pause are at its time");

    // A replay, or a device that joins late, meets the same events at the same game times.
    Listener replay;
    partial::TimelineEvents again;
    again.open(0, timeline_event_bytes, replay.apply());
    again.poll(pair.root.state().timeline);
    require(replay.applied == listener.applied, "the same numbers and game times on the root's copy");

    // A refusal applies nothing and is tried again; an applied count skips what was applied.
    Listener late;
    late.refuse = true;
    partial::TimelineEvents resumed;
    resumed.open(1, timeline_event_bytes, late.apply());
    resumed.poll(timeline);
    late.refuse = false;
    resumed.poll(timeline);
    require(late.applied.size() == 2 && late.applied[0] == listener.applied[1], "after a refusal, from where it stood");
    std::cout << "timeline: " << pair.frames << " root frames for 3 events and 3 boundaries, one push lost\n";
}

/// Budget: game events stop leaving room for an organizer pause and resume and a root restart's boundaries; the root's
/// `fits` refuses before anything changes.
void timeline_budget() {
    Pair pair;
    auto& root = pair.root;
    root.poll(0);
    root.begin_session(9, 1, 0, tet::RootType::Partial, 0);
    root.start(10);

    const Bytes args(200, 0xff); // 207 bytes an event at its widest time difference.
    std::size_t pushed = 0;
    std::uint64_t now = 20;

    while (root.fits(1, args)) {
        require(root.push(1, args, now += 20), "an event that fits is pushed");
        ++pushed;
    }

    require(root.state().timeline.bytes() + 207 + Timeline::restart_reserve + Timeline::organizer_reserve >
                Timeline::capacity,
            "refused only once it would cut into the reserves");
    require(pushed >= (Timeline::capacity - 10 - Timeline::restart_reserve - Timeline::organizer_reserve) / 207,
            "at least the build's count of guaranteed events");

    // The organizer can still pause and resume at least once.
    root.pause(now += 20);
    root.start(now += 20);
    require(root.state().timeline.running() && root.state().timeline.boundaries() == 3, "one more pause and resume");

    // A push is owed once its record is journaled, so only the capacity refuses it, after a restart's pause too.
    std::size_t owed = 0;

    while (root.push(1, Bytes{1}, now += 20))
        ++owed;

    const auto before = root.state();
    require(!root.push(1, Bytes{1}, now += 20) && root.state() == before, "one over the capacity changes nothing");
    require(root.state().timeline.bytes() + 4 > Timeline::capacity, "refused only at the capacity");
    std::cout << "timeline budget: " << pushed << " events of 207 B fit, then one organizer pause and resume; then "
              << owed << " owed pushes to the capacity\n";
}

/// Flash bytes the root and a device write for a session's timeline: fifty game events of three small arguments, and a
/// timeline filled with organizer pauses and resumes. Each step passes the register on, so the device adopts every
/// command; clock saves are included. A reboot of either rebuilds the register from its journal.
void timeline_flash() {
    const auto measure = [](const char* what, const std::function<bool(Pair&, std::uint64_t)>& command) {
        Pair pair;
        auto& root = pair.root;
        root.poll(0);
        root.begin_session(9, 1, 0, tet::RootType::Partial, 0);
        root.start(10);
        std::uint64_t now = 20;

        for (; now < 2'000; now += 20)
            pair.step(now);

        const auto root_before = pair.root_flash.bytes_written, device_before = pair.device_flash.bytes_written;
        std::size_t commands = 0;

        for (; command(pair, now); ++commands) {
            for (const auto end = now + 100; now < end; now += 20)
                pair.step(now);
        }

        for (const auto end = now + 3'000; now < end; now += 20)
            pair.step(now);

        require(pair.device.state() == root.state(), "the device holds the root's register");

        // Boot rebuilds the register from the newest whole one and the entry records after it.
        for (auto* flash : {&pair.root_flash, &pair.device_flash}) {
            esp_partition_t copy = *flash;
            const tet::Device again{&copy, flash == &pair.root_flash ? Pair::root_mac : Pair::device_mac,
                                    tet::frame_bytes, flash == &pair.root_flash, pair.random, [](const tet::Register&) {}};
            require(again.state() == root.state(), "a reboot rebuilds the same register");
        }
        std::cout << "timeline flash, " << what << ": " << commands << " commands, register "
                  << encode(root.state()).size() << " B; written: root " << pair.root_flash.bytes_written - root_before
                  << " B, device " << pair.device_flash.bytes_written - device_before << " B\n";
    };

    const auto& args = won_args;
    measure("50 game events", [&](Pair& pair, std::uint64_t now) {
        return pair.root.state().timeline.game_events() < 50 && pair.root.push(2, args, now);
    });
    measure("organizer pauses until full", [](Pair& pair, std::uint64_t now) {
        try {
            pair.root.state().timeline.running() ? pair.root.pause(now) : pair.root.start(now);
            return true;
        } catch (const std::runtime_error&) {
            return false;
        }
    });
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_root_tests <package-partial-golden.hex>");
    root_records();
    ack_batch();
    register_timeline();
    timeline_provisioning();
    timeline_flood();
    timeline_budget();
    timeline_flash();

    const auto bytes = read_hex(argv[1]);
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    bricks::tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = bricks::tet::decode_package_index(library.package_source(id));
    const auto load = [&] {
        const auto class_index = *index.find_class("game");
        return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                     index.adapter_range(class_index, "generic"),
                                                     bayou::SessionGame::arena_bytes);
    };

    root_play(load);
    refused_timeline_events(load);
    snapshots(load);
    full_root(load);
    capacity(load);
    recovery(load);
    std::cout << "partial root records, root play, acks and the timeline passed\n";
}
