#include "bricks/tet/bayou/host.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <new>
#include <numeric>
#include <source_location>

// Guests: cards of the `card-trucks` example visiting two box hosts and reported to a full root.
// See tet/docs/guests.md.

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

using Outcome = bayou::Host::Visit::Outcome;
using Status = bayou::CardStore::Status;
using Commit = bayou::CardStore::Commit;

// Heap accounting for the host's RAM measurement: bytes held now, and the most held since the last reset.
namespace heap {

std::size_t held = 0;
std::size_t peak = 0;

} // namespace heap

void* operator new(std::size_t size) {
    auto* block = static_cast<std::size_t*>(std::malloc(size + sizeof(std::max_align_t)));

    if (!block)
        throw std::bad_alloc();

    *block = size;
    heap::held += size;
    heap::peak = std::max(heap::peak, heap::held);
    return reinterpret_cast<char*>(block) + sizeof(std::max_align_t);
}

void operator delete(void* pointer) noexcept {
    if (!pointer)
        return;

    auto* block = reinterpret_cast<std::size_t*>(static_cast<char*>(pointer) - sizeof(std::max_align_t));
    heap::held -= *block;
    std::free(block);
}

void* operator new[](std::size_t size) {
    return operator new(size);
}

void operator delete[](void* pointer) noexcept {
    operator delete(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

namespace {

void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": guest check failed\n";
        std::abort();
    }
}

/**
 * @brief An NXP NTAG in memory, an NTAG215 unless given another page count. The card can leave the field at a chosen
 * write: that write reaches the card whole, torn or not at all, and every later access fails until it is presented
 * again.
 */
class FakeCard final : public bayou::CardSession {
  public:
    enum class Leave { Before, Landed, Torn };

    std::vector<Page> _pages;
    std::vector<std::uint8_t> _uid{0x04, 0x11, 0x22, 0x33, 0x44, 0x00, 0x00};
    std::size_t _page_count;
    std::size_t _writes = 0;
    std::optional<std::size_t> _leave_at; ///< Index of the write during which the card leaves.
    Leave _leave = Leave::Before;
    bool _present = true;

    explicit FakeCard(std::uint16_t serial, std::size_t pages = 135) : _pages(pages), _page_count(pages) {
        _uid[5] = static_cast<std::uint8_t>(serial >> 8);
        _uid[6] = static_cast<std::uint8_t>(serial);
    }

    /// The card's id: its UID's six serial bytes.
    std::uint64_t id() const {
        return 0x11'2233'4400'00 | std::uint64_t{_uid[5]} << 8 | _uid[6];
    }

    std::span<const std::uint8_t> uid() const override {
        return _uid;
    }

    std::size_t page_count() const override {
        return _page_count;
    }

    bool read(std::size_t page, Page& out) override {
        if (!_present || page >= _pages.size())
            return false;

        out = _pages[page];
        return true;
    }

    bool write(std::size_t page, const Page& in) override {
        if (!_present || page >= _pages.size())
            return false;

        if (_leave_at && _writes == *_leave_at) {
            ++_writes;
            _present = false;

            if (_leave == Leave::Landed)
                _pages[page] = in;

            if (_leave == Leave::Torn)
                _pages[page] = {in[0], in[1], 0xde, 0xad};

            return false;
        }

        ++_writes;
        _pages[page] = in;
        return true;
    }

    /// Leave during the `index`th write from now.
    void leave_after(std::size_t index, Leave how) {
        _leave_at = _writes + index;
        _leave = how;
    }

    void present() {
        _present = true;
        _leave_at.reset();
    }
};

struct Flash {
    esp_partition_t journal{16 * 4096}, a{32 * 4096}, b{32 * 4096};

    tet::test::Node::Storage storage() {
        return {&journal, &a, &b};
    }
};

/// The truck's state bytes on a card: cargo a u8 at 0, delivered and inspections u32s at 1 and 5; visits a word after.
std::uint32_t delivered(const bayou::CardImage::Slot& slot) {
    return static_cast<std::uint32_t>(bayou::load_value(slot.state, {.offset = 1, .width = 4}));
}

std::uint32_t inspections(const bayou::CardImage::Slot& slot) {
    return static_cast<std::uint32_t>(bayou::load_value(slot.state, {.offset = 5, .width = 4}));
}

constexpr std::uint64_t root_mac = 11, a_mac = 22, b_mac = 33;
constexpr std::uint32_t a_owner = 2, b_owner = 3;

/// A load's ring entry at host A: the code byte, a u8 amount of 2 and A's id in six bytes, little endian.
constexpr std::array<std::uint8_t, bayou::device_limits::card_entry_bytes> loaded_at_a{2, 2, a_mac};

/// A full root and two box hosts, A and B. Either host can be cut off from the root, and rebooted.
class Field {
  public:
    std::vector<std::uint8_t> _bytes;
    tet::PackageIndex _index;
    std::filesystem::path _directory;
    Flash _root_flash, _a_flash, _b_flash;
    std::unique_ptr<tet::test::Node> _root, _a, _b;
    std::uint64_t _now = 0;
    bool _a_linked = true, _b_linked = true;
    std::uint64_t _setup = 0;
    std::uint64_t _nonce = 7; ///< Every session differs, so that each gets a run of its own.

    Field(const std::string& packages, std::filesystem::path directory)
        : _bytes(tet::test::read_package(packages, "trucks")), _index(tet::decode_package_index(_bytes)),
          _directory(std::move(directory)) {
        boot_root();
        boot(_a, _a_flash, a_mac);
        boot(_b, _b_flash, b_mac);
        const tet::Setup setup{.name = "trucks", .revision = 1, .game = _index.name, .entries = {}};
        _setup = _root->library().put(tet::encode(setup));
        _root->library().put(_bytes);

        for (auto* host : {_a.get(), _b.get()}) {
            host->library().put(_bytes);
            host->library().put(tet::encode(setup));
        }

        new_session();
        _root->start(_now);
        run(2000);
    }

    tet::test::Node& root() {
        return *_root;
    }

    tet::test::Node& a() {
        return *_a;
    }

    tet::test::Node& b() {
        return *_b;
    }

    void new_session() {
        const auto session = _root->create_session(_setup, _now);
        require(session != 0);

        for (auto* host : {_a.get(), _b.get()})
            host->library().put(_root->library().read(session));

        run(_now + 3000);
        require(_root->problem().empty() && _a->problem().empty() && _b->problem().empty());
        require(_a->status() == tet::test::Node::Status::Loaded && _b->status() == tet::test::Node::Status::Loaded);
    }

    void run(std::uint64_t until) {
        for (; _now < until; _now += 100) {
            _root->poll(_now);
            _a->poll(_now);
            _b->poll(_now);
        }
    }

    template <class Done> void run_until(Done&& done, std::uint64_t limit) {
        const auto end = _now + limit;

        while (!done()) {
            require(_now < end);
            run(_now + 1000);
        }
    }

    /// Long enough for the root to commit what the hosts journaled, and for them to learn it.
    void settle() {
        run(_now + 40'000);
    }

    void reboot_a() {
        _a.reset();
        boot(_a, _a_flash, a_mac);
        _a->poll(_now);
        require(_a->status() == tet::test::Node::Status::Loaded);
    }

    std::uint32_t run_tag() const {
        const auto& control = _root->device().state();
        return bayou::CardStore::run_tag(control.session, control.run);
    }

    bayou::Host::Visit visit(tet::test::Node& host, bayou::CardSession& card, const std::string& input) {
        return host.visit(card, input, _now);
    }

    std::vector<bayou::CardReports::Event> reports(std::uint64_t card) const {
        return _root->card_reports()->card(card);
    }

  private:
    void boot_root() {
        auto services = bayou::file_root_services(_directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                               .total_arena_bytes = bayou::SessionGame::arena_bytes});
        _root = std::make_unique<tet::test::Node>(
            _root_flash.storage(), root_mac, "laptop", "", tet::bayou::link_datagram_bytes, true, [this] { return ++_nonce; }, tet::RootType::Full,
            services);
        wire(*_root, [this](const auto& packet) {
            if (_a_linked)
                _a->receive(root_mac, packet, _now);

            if (_b_linked)
                _b->receive(root_mac, packet, _now);
        });
    }

    void boot(std::unique_ptr<tet::test::Node>& host, Flash& flash, std::uint64_t mac) {
        host = std::make_unique<tet::test::Node>(flash.storage(), mac, "reader", "box", tet::bayou::link_datagram_bytes,
                                                 false, [mac] { return mac; });
        wire(*host, [this, mac](const auto& packet) {
            if (mac == a_mac ? _a_linked : _b_linked)
                _root->receive(mac, packet, _now);
        });
    }
};

/// The build's card layout for the example truck, and the reasons a package is refused.
void package_carries_the_card_layout(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    require(index.classes.size() == 2 && index.classes[0].name == "box" && !index.classes[0].guest);
    require(index.classes[0].provisions == 1);
    const auto& truck = index.classes[1].guest;
    require(truck.has_value());
    // Events by name: inspect (state only), load, unload, visit. An entry's payload is a code byte, a u8 amount and a
    // 6-byte box id, 8 bytes in two pages: 25 entries on an NTAG215, 32 on an NTAG216, too few on an NTAG213.
    require(*truck == tet::PackageIndex::Guest{.hosts = 1,
                                               .ring = {0, 25, 32},
                                               .state_pages = 3,
                                               .targets = 1,
                                               .entry_bytes = 8,
                                               .recorded = 0b1110});
    require(truck->used_pages(25) == 6 + 2 * 8 + 25 * 4);

    // A guest class needs a host class, and cannot be the singleton; a host provisions a guest class it hosts.
    auto spec = tet::test::decode_spec(bytes);
    require(tet::test::encode_package(spec) == bytes);
    const auto refused = [&](auto change) {
        auto copy = spec;
        change(copy);

        try {
            tet::decode_package_index(tet::test::encode_package(copy));
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };
    require(refused([](auto& s) { s.classes[1].guest->hosts = 2; }));
    require(refused([](auto& s) { s.classes[1].guest->hosts = 4; }));
    require(refused([](auto& s) { s.classes[1].guest->ring[1] = 26; }));
    require(refused([](auto& s) { s.classes[1].guest->entry_bytes = 18; }));
    require(refused([](auto& s) { s.classes[1].singleton = true; }));
    require(refused([](auto& s) { s.classes[0].provisions = 0; }));
    require(!refused([](auto& s) { s.classes[1].guest->ring[1] = 24; }));
    require(!refused([](auto& s) { s.classes[0].provisions.reset(); }));

    // A resident cannot join with a guest class.
    const tet::Setup setup{.name = "wrong", .revision = 1, .game = index.name, .entries = {}};
    const auto problems = tet::join_problems(index, setup, 1, 5, "reader", "truck");
    require(problems.size() == 1 && problems[0].code == tet::SetupProblem::Code::GuestClass);
}

/// A setup's card rows travel with it and are checked against the game: a guest class, a match, its keys.
void setup_card_rows(const std::string& packages) {
    using Card = tet::Setup::Card;
    using Code = tet::SetupProblem::Code;
    const auto index = tet::decode_package_index(tet::test::read_package(packages, "trucks"));
    const tet::Setup setup{.name = "cards",
                           .revision = 1,
                           .game = index.name,
                           .entries = {},
                           .cards = {{.match = Card::uid_match, .uid = 0x1122'3344'5566, .class_name = "truck"},
                                     {.match = Card::colour_match | Card::marking_match,
                                      .colour = 3,
                                      .marking = 700,
                                      .class_name = "truck"}}};
    require(tet::decode_setup(tet::encode(setup)) == setup);
    require(tet::validate_setup(index, setup, root_mac, "").empty());

    const auto problems = [&](Card row) {
        auto copy = setup;
        copy.cards.push_back(std::move(row));
        std::vector<Code> out;

        for (const auto& problem : tet::validate_setup(index, copy, root_mac, ""))
            out.push_back(problem.code);

        return out;
    };
    require(problems({.match = Card::uid_match, .uid = 0x1122'3344'5566, .class_name = "truck"}) ==
            std::vector{Code::CardRow});
    require(problems({.match = 0, .class_name = "truck"}) == std::vector{Code::CardRow});
    require(problems({.match = Card::uid_match | Card::colour_match, .uid = 9, .class_name = "truck"}) ==
            std::vector{Code::CardRow});
    require(problems({.match = Card::colour_match, .class_name = "ghost"}) == std::vector{Code::UnknownClass});
    require(problems({.match = Card::colour_match, .class_name = "box"}) == std::vector{Code::CardRow});
    require(problems({.match = Card::colour_match, .class_name = "truck", .values = {{.key = 1, .value = 2}}}) ==
            std::vector{Code::ExtraKey});
}

/// Card checks below the visit: models, NXP UIDs, lock bits, layout and UID, slot conflicts and provisioning.
void card_store_checks_cards(const std::string& packages) {
    const auto index = tet::decode_package_index(tet::test::read_package(packages, "trucks"));
    const auto layout = *index.classes[1].guest;
    const bayou::CardImage::Slot state{};
    bayou::CardImage image;
    bayou::CardImage::Header header;

    // Only NXP's 7-byte UIDs and NTAG213, 215 and 216 page counts; the truck does not fit an NTAG213.
    FakeCard other(1);
    other._uid[0] = 0x05;
    FakeCard short_uid(2);
    short_uid._uid.resize(4);
    FakeCard unknown(3, 100);
    FakeCard small(4, 45);

    for (auto* card : {&other, &short_uid, &unknown})
        require(bayou::CardStore::write_label(*card, {}) == Status::Unsupported);

    require(bayou::CardStore(small, layout, 2, 9).check() == Status::Undersized);

    FakeCard locked(5);
    locked._pages[2] = {0, 0, 0x20, 0};
    require(bayou::CardStore(locked, layout, 2, 9).check() == Status::Locked);

    // Each model takes its own ring; an NTAG216's 32 entries reach page 155.
    for (const auto pages : {135u, 231u}) {
        FakeCard card(6, pages);
        bayou::CardStore store(card, layout, 2, 9);
        require(store.check() == Status::Ok && store.provision(state, header) == Commit::Committed);
        require(store.ring() == (pages == 135 ? 25u : 32u));
        require(header.card == card.id() && header.class_id() == 2 && (header.layout >> 8 & 0xff) == store.ring());
        require(store.load(header, image) == Status::Ok && image.slot.revision == 1 && image.slot.pending == 0);
    }

    FakeCard card(7);
    require(bayou::CardStore(card, layout, 2, 9).provision(state, header) == Commit::Committed);
    std::optional<bayou::CardImage::Header> read;
    require(bayou::CardStore::read_header(card, read) && read && read->run == 9 && read->card == card.id());
    require(bayou::CardStore(card, layout, 1, 9).load(header, image) == Status::WrongLayout);

    // A copy of the pages on a card with another UID.
    FakeCard copy(8);
    copy._pages = card._pages;
    require(bayou::CardStore(copy, layout, 2, 9).load(header, image) == Status::WrongCard);

    // Two slots claiming one revision with different contents.
    require(bayou::CardStore(card, layout, 2, 9).load(header, image) == Status::Ok);
    auto twin = image.slot;
    twin.state[0] = 5;
    require(bayou::CardStore(card, layout, 2, 9).commit(image, twin) == Commit::Committed);
    require(bayou::CardStore(card, layout, 2, 9).load(header, image) == Status::Conflict);

    // The persistent page: a marker, a colour and a marking; anything else is unlabelled.
    std::optional<bayou::CardLabel> label;
    require(bayou::CardStore::read_label(card, label) && !label);
    require(bayou::CardStore::write_label(card, {.colour = 3, .marking = 700}) == Status::Ok);
    require(card._pages[4] == bayou::CardSession::Page{0x50, 3, 0xbc, 0x02});
    require(bayou::CardStore::read_label(card, label) && label == bayou::CardLabel{3, 700});

    // A page that holds the label already is not written again.
    const auto writes = card._writes;
    require(bayou::CardStore::write_label(card, {.colour = 3, .marking = 700}) == Status::Ok && card._writes == writes);
}

/// One card moves A, B, A: state travels on the card, and the root holds each event once.
void card_moves_between_hosts(Field& field) {
    FakeCard card(7);

    // The first visit provisions the card as the box's default, a truck, and runs the event.
    auto visit = field.visit(field.a(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.card_id == card.id() && visit.number == 1 && visit.reported);
    require(visit.slot.state[0] == 2 && visit.slot.pending == 1);
    field.settle();
    auto reports = field.reports(card.id());
    require(reports.size() == 1 && reports[0].reporter == a_owner);
    // The report carries the ring entry as the card holds it, which A's class copied without reading; the root keeps
    // it as it is, zeros past the truck's entry bytes.
    require(reports[0].report.entry == loaded_at_a);

    // B never heard of event 1 being confirmed: it reports it again, and the root keeps one copy.
    visit = field.visit(field.b(), card, "unload");
    require(visit.outcome == Outcome::Committed && visit.number == 2 && visit.re_reported == 1 && visit.confirmed == 0);
    require(visit.slot.state[0] == 0 && delivered(visit.slot) == 2 && visit.slot.pending == 3);

    // Back at A: the root confirmed event 1 to A, so its ring entry is freed; event 2 is new to A.
    visit = field.visit(field.a(), card, "visit");
    require(visit.outcome == Outcome::Committed && visit.number == 3 && visit.confirmed == 1 && visit.re_reported == 1);
    require(visit.slot.targets[0] == 1 && visit.slot.pending == 0b110);

    // A state-only event takes a number but no ring entry.
    visit = field.visit(field.a(), card, "inspect");
    require(visit.outcome == Outcome::Committed && visit.number == 4 && visit.reported && visit.slot.pending == 0b110);
    require(inspections(visit.slot) == 1);

    // A guard that fails refuses the event and changes nothing.
    visit = field.visit(field.a(), card, "unload");
    require(visit.outcome == Outcome::Refused && visit.slot.events == 4);

    field.settle();
    reports = field.reports(card.id());
    require(reports.size() == 4);

    for (std::uint32_t i = 0; i < 4; ++i)
        require(reports[i].report.number == i + 1 && reports[i].report.card == card.id());

    // The unload happened at B, whose id the truck recorded.
    require(reports[1].report.entry[2] == b_mac && reports[0].report.recorded && !reports[3].report.recorded);
    require(field.root().card_reports()->counts().duplicates == 2);
    require(field.root().card_reports()->counts().conflicts == 0);

    // B learns its reports of events 1 and 2 are committed; event 3 is new to B.
    visit = field.visit(field.b(), card, "");
    require(visit.outcome == Outcome::NoEvent && visit.confirmed == 1 && visit.re_reported == 1);
    field.settle();
    visit = field.visit(field.b(), card, "");
    require(visit.confirmed == 1 && visit.slot.pending == 0);
    require(field.reports(card.id()).size() == 4 && field.root().card_reports()->counts().conflicts == 0);
}

/**
 * The card leaves during each write of provisioning: until the header's checksum page lands the card is provisioned
 * again at its next visit, and either way it starts with no event. The torn visit read the card's id.
 */
void provisioning_torn_at_every_write(Field& field) {
    // Two slot checksums invalidated, slot A's 7 words and checksum, the header's 5 words and checksum: 16 writes.
    constexpr std::size_t writes = 2 + 8 + 6;
    std::uint16_t serial = 500;

    for (std::size_t step = 0; step < writes; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            FakeCard card(serial++);
            card.leave_after(step, how);
            const auto visit = field.visit(field.a(), card, "load");
            require(visit.outcome == (step == writes - 1 ? Outcome::Ambiguous : Outcome::NotCommitted));
            require(visit.id() == card.id());

            card.present();
            const auto next = field.visit(field.b(), card, "load");
            require(next.outcome == Outcome::Committed && next.number == 1 && next.slot.state[0] == 2);
        }
    }
}

/// A card of another session's run of one number, as another root's would be, is provisioned anew under this run's tag.
void card_of_another_session(Field& field) {
    const auto& control = field.root().device().state();
    FakeCard card(800);
    bayou::CardImage::Header header;
    const auto tag = bayou::CardStore::run_tag(control.session + 1, control.run);
    bayou::CardStore other(card, *field._index.classes[1].guest, 2, tag);
    require(other.provision({.state = {9}}, header) == Commit::Committed);
    require(field.visit(field.a(), card, "load").slot.state[0] == 2);

    std::optional<bayou::CardImage::Header> read;
    require(bayou::CardStore::read_header(card, read) && read->run == field.run_tag());
}

/**
 * The card leaves during each write of a visit. Before the commit page the previous state stands and nothing is
 * reported; on the commit page the visit is ambiguous, and the next host finds out which state stands and reports the
 * event exactly when it is on the card.
 */
void card_leaves_during_every_write(Field& field) {
    // A recorded event writes its ring entry (a page of its number, two pages of payload bytes, checksum), then 4
    // state words, the revision, event count and pending mask, and the checksum page last: 12 writes.
    constexpr std::size_t writes = 4 + 8;
    std::uint16_t serial = 100;
    std::vector<std::pair<std::uint64_t, bool>> cards;

    for (std::size_t step = 0; step < writes; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            FakeCard card(serial++);
            require(field.visit(field.a(), card, "").outcome == Outcome::NoEvent);
            card.leave_after(step, how);
            const auto visit = field.visit(field.a(), card, "load");
            const auto last = step == writes - 1;
            require(visit.outcome == (last ? Outcome::Ambiguous : Outcome::NotCommitted) && !visit.reported);

            // Presented again at B, which runs no event of its own.
            card.present();
            const auto next = field.visit(field.b(), card, "");
            const auto on_card = last && how == FakeCard::Leave::Landed;
            require(next.outcome == Outcome::NoEvent && next.slot.events == (on_card ? 1u : 0u));
            require(next.slot.state[0] == (on_card ? 2u : 0u) && next.re_reported == (on_card ? 1u : 0u));
            cards.emplace_back(card.id(), on_card);
        }
    }

    field.settle();

    for (const auto& [id, on_card] : cards) {
        const auto reports = field.reports(id);
        require(reports.size() == (on_card ? 1u : 0u));

        if (on_card)
            require(reports[0].report.entry == loaded_at_a && reports[0].reporter == b_owner);
    }
}

/// A host commits the card and loses power before journaling: the next host reports the event for it.
void host_dies_before_its_report(Field& field, const std::string& packages) {
    FakeCard card(200);
    require(field.visit(field.a(), card, "").outcome == Outcome::NoEvent);

    // A's host, as it was when power failed: its journal append never happens.
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    bayou::Host dying(field._index, code, 0, "reader", field.run_tag(), a_mac);
    const auto visit = dying.visit(card, "load", {.now = field._now, .game = 0}, true, *field.a().owner(a_owner),
                                   [](const auto&) { return std::optional<std::uint32_t>(); });
    require(visit.outcome == Outcome::Committed && visit.number == 1 && !visit.reported);

    const auto next = field.visit(field.b(), card, "");
    require(next.re_reported == 1 && next.slot.events == 1);
    field.settle();
    const auto reports = field.reports(card.id());
    // The entry B read back carries the load's u8 amount and A's id at their widths, as A recorded them.
    require(reports.size() == 1 && reports[0].reporter == b_owner && reports[0].report.entry == loaded_at_a);
}

/// A report keeps a ring entry's bytes whole, a full entry at most, and nothing past them.
void card_reports_keep_entries_whole() {
    bayou::CardReport report{.class_id = 2, .card = 0x1122'3344'5566, .number = 3};
    std::iota(report.entry.begin(), report.entry.end(), std::uint8_t{1});
    const auto payload = report.encode<bayou::device_limits::payload_bytes>();
    require(payload && bayou::CardReport::decode(*payload) == report);
    auto padded = *payload;
    padded[bayou::CardReport::header_bytes + bayou::device_limits::card_entry_bytes] = 1;
    require(!bayou::CardReport::decode(padded));
    report.entry[0] = 0;
    require(!report.encode<bayou::device_limits::payload_bytes>());
}

/**
 * Cut off from the root, a host fills the card's ring; the card refuses further recorded events until a host
 * learns the root has committed their reports. A reboot in between keeps what the host reported.
 */
void ring_fills_until_confirmed(Field& field) {
    FakeCard card(300);
    require(field.visit(field.a(), card, "").outcome == Outcome::NoEvent);
    field._a_linked = false;

    // The truck's ring holds 25 entries of 16 bytes on an NTAG215.
    for (std::uint32_t i = 1; i <= 25; ++i) {
        const auto visit = field.visit(field.a(), card, "visit");
        require(visit.outcome == Outcome::Committed && visit.number == i && visit.reported);
    }

    auto visit = field.visit(field.a(), card, "visit");
    require(visit.outcome == Outcome::RingFull && visit.slot.events == 25 && visit.slot.pending == 0x1ff'ffff);

    // State-only events still run.
    visit = field.visit(field.a(), card, "inspect");
    require(visit.outcome == Outcome::Committed && visit.number == 26);

    // After a reboot, A still knows it reported every pending entry: it reports none of them again.
    field.reboot_a();
    visit = field.visit(field.a(), card, "");
    require(visit.outcome == Outcome::NoEvent && visit.re_reported == 0 && visit.confirmed == 0);

    // A's link backs off while it is cut off, so the root may take a few minutes to hear it again.
    field._a_linked = true;
    const auto& history = *field.a().owner(a_owner);
    field.run_until([&] { return history.progress().committed == history.progress().received[1]; }, 600'000);
    visit = field.visit(field.a(), card, "visit");
    require(visit.outcome == Outcome::Committed && visit.confirmed == 25 && visit.number == 27 &&
            visit.slot.pending == 1);
    require(visit.slot.targets[0] == 26);
    field.settle();
    require(field.reports(card.id()).size() == 27);
}

/**
 * A card's class at its first visit: a row naming its UID, else the first row matching its persistent page, else the
 * host's default; the first match decides, and a class this host does not run leaves the card unhosted. A card keeps
 * its class for the run when it is relabelled.
 */
void precedence(Field& field, const std::string& packages) {
    using Card = tet::Setup::Card;
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    FakeCard named(600), red(601), marked(602), plain(603);
    const std::vector<Card> rows{{.match = Card::uid_match, .uid = named.id(), .class_name = "box"},
                                 {.match = Card::colour_match, .colour = 3, .class_name = "truck"},
                                 {.match = Card::marking_match, .marking = 7, .class_name = "box"}};
    bayou::Host host(field._index, code, 0, "reader", field.run_tag(), a_mac, rows);
    const auto visit = [&](bayou::Host& host, FakeCard& card) {
        return host.visit(card, "load", {.now = field._now, .game = 0}, true, *field.a().owner(a_owner),
                          [](const auto&) { return std::optional<std::uint32_t>(1); });
    };

    for (auto* card : {&named, &red})
        require(bayou::CardStore::write_label(*card, {.colour = 3, .marking = 7}) == Status::Ok);

    require(bayou::CardStore::write_label(marked, {.colour = 1, .marking = 7}) == Status::Ok);

    // The UID row names a class this box does not run: the colour row and the default are not tried.
    require(visit(host, named).outcome == Outcome::NotHosted && named._writes == 1);
    // Colour 3 comes before marking 7 in the setup.
    require(visit(host, red).outcome == Outcome::Committed);
    require(visit(host, marked).outcome == Outcome::NotHosted);
    require(visit(host, plain).outcome == Outcome::Committed);

    // Relabelled to match the box row, the truck stays a truck for the run.
    require(bayou::CardStore::write_label(red, {.colour = 1, .marking = 7}) == Status::Ok);
    require(visit(host, red).outcome == Outcome::Committed && visit(host, red).slot.events == 3);

    // Without the box's default nothing matches an unlabelled card.
    auto index = field._index;
    index.classes[0].provisions.reset();
    bayou::Host bare(index, code, 0, "reader", field.run_tag(), a_mac);
    FakeCard unmatched(604);
    require(visit(bare, unmatched).outcome == Outcome::NotHosted && unmatched._writes == 0);
}

/// Paused runs no event; an unknown card and a host without guest classes refuse; a new run reprovisions.
void refusals(Field& field) {
    FakeCard card(400);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);

    // The root has no class of its own, so it hosts no card.
    require(field.visit(field.root(), card, "load").outcome == Outcome::NotHosted);

    FakeCard small(401, 45), unknown(402, 100);
    unknown._uid[0] = 0x05;
    auto visit = field.visit(field.a(), small, "load");
    require(visit.outcome == Outcome::Rejected && visit.card == Status::Undersized);
    visit = field.visit(field.a(), unknown, "load");
    require(visit.outcome == Outcome::Rejected && visit.card == Status::Unsupported);

    // The card game does not allow pausing; Device::pause stands in for the pause a root restart makes. A card is
    // still provisioned while paused.
    FakeCard fresh(403);
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    require(field.visit(field.a(), card, "load").outcome == Outcome::NoEvent);
    require(field.visit(field.a(), fresh, "load").outcome == Outcome::NoEvent && fresh._writes == 16);
    field.root().start(field._now);
    field.run(field._now + 2000);
    require(field.visit(field.a(), card, "load").outcome == Outcome::Committed);

    // A new run: the card belongs to the old one and is provisioned again at its first visit, its pending ring entries
    // dropped.
    field.new_session();
    field.root().start(field._now);
    field.run(field._now + 2000);
    visit = field.visit(field.b(), card, "load");
    require(visit.outcome == Outcome::Committed && visit.number == 1 && visit.slot.pending == 1 && visit.re_reported == 0);
}

/// A host in labelling mode writes each card's persistent page, the marking counting up, and runs no game.
void labelling(Field& field) {
    auto& host = field.a();
    FakeCard first(700), second(701);
    host.label(bayou::CardLabel{.colour = 3, .marking = 7});
    auto visit = field.visit(host, first, "load");
    require(visit.outcome == Outcome::NoEvent && visit.id() == first.id() && first._writes == 1);
    require(field.visit(host, second, "load").outcome == Outcome::NoEvent);
    host.label(std::nullopt);

    std::optional<bayou::CardLabel> label;
    require(bayou::CardStore::read_label(second, label) && label == bayou::CardLabel{3, 8});
    require(field.visit(host, first, "load").outcome == Outcome::Committed);
}

/**
 * The renderer learns of the card on the reader as plain arguments: the type while the hardware reports one, the card id
 * once a visit read it, or why the visit refused it; nothing once the card is gone. The box's renderer shows them.
 */
void rendering_a_visit(Field& field) {
    auto& host = field.a();
    auto& reader = host.hardware();
    const auto shown = [&] { return host.render(field._now).value_or("none"); };
    const auto served = shown();
    require(served.find(' ') == std::string::npos);

    reader._guest = tet::GuestType::Card;
    require(shown() == served + " card reading");

    FakeCard card(31);
    require(field.visit(host, card, "load").outcome == Outcome::Committed);
    require(shown() == served + " card " + std::to_string(card.id()));

    FakeCard small(32, 45);
    require(field.visit(host, small, "load").outcome == Outcome::Rejected);
    require(shown() == served + " card Undersized");

    // The card leaves: the renderer hears of no guest, and the next card starts unread.
    reader._guest.reset();
    require(shown() == served);
    reader._guest = tet::GuestType::Card;
    require(shown() == served + " card reading");
    reader._guest.reset();

    // The tick hands the same text to the hardware.
    host.tick(field._now);
    require(reader._shown == served);
}

/// What a host holds for guest classes besides its own session, measured on the build machine.
void host_memory(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    const auto code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto before = heap::held;
    heap::peak = heap::held;
    auto host = std::make_unique<bayou::Host>(index, code, 0, "reader", 1, a_mac);
    const auto loading_peak = heap::peak - before;
    const auto resident = heap::held - before;
    std::cout << "host (build machine, " << sizeof(void*) * 8 << "-bit): Host " << sizeof(bayou::Host)
              << " B, resident with the truck class " << resident << " B, loading peak " << loading_peak << " B (arena "
              << bayou::Host::arena_bytes << " B); CardImage on the stack " << sizeof(bayou::CardImage) << " B\n";
    // 49,152 B on this machine:
    // the ESP32-C3 firmware leaves DRAM to spare (tet/docs/guests.md#memory-and-timing).
    require(resident < bayou::Host::arena_bytes + 24 * 1024);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    const std::string packages = argv[1];
    package_carries_the_card_layout(packages);
    setup_card_rows(packages);
    card_store_checks_cards(packages);
    card_reports_keep_entries_whole();
    host_memory(packages);

    const auto directory = std::filesystem::temp_directory_path() / ("tet-host-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    {
        Field field(packages, directory);
        card_moves_between_hosts(field);
        provisioning_torn_at_every_write(field);
        card_of_another_session(field);
        card_leaves_during_every_write(field);
        host_dies_before_its_report(field, packages);
        ring_fills_until_confirmed(field);
        precedence(field, packages);
        refusals(field);
        labelling(field);
        rendering_a_visit(field);
    }

    std::filesystem::remove_all(directory);
    std::cout << "guest cards, host reports and the root's card view passed\n";
}
