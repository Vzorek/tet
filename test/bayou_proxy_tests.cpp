#include "bricks/tet/bayou/proxy.hpp"
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <new>
#include <source_location>

// Proxied devices: cards of the `card-trucks` example carried between two box readers and reported to a full root.
// See tet/docs/proxied-devices.md.

namespace tet = bricks::tet;
namespace bayou = tet::bayou;

using Outcome = bayou::ProxyHost::Tap::Outcome;
using Status = bayou::CardStore::Status;
using Commit = bayou::CardStore::Commit;

// Heap accounting for the reader's RAM measurement: bytes held now, and the most held since the last reset.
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
        std::cerr << where.file_name() << ':' << where.line() << ": proxied device check failed\n";
        std::abort();
    }
}

/**
 * @brief An NTAG215 in memory. The card can leave the field at a chosen write: that write reaches the card whole,
 * torn or not at all, and every later access fails until it is presented again.
 */
class FakeCard final : public bayou::CardSession {
  public:
    enum class Leave { Before, Landed, Torn };

    std::vector<Page> _pages = std::vector<Page>(135);
    std::vector<std::uint8_t> _uid{0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    std::size_t _page_count = 135;
    std::size_t _writes = 0;
    std::optional<std::size_t> _leave_at; ///< Index of the write during which the card leaves.
    Leave _leave = Leave::Before;
    bool _present = true;

    explicit FakeCard(std::uint8_t serial = 0x66) {
        _uid.back() = serial;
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

constexpr std::uint64_t root_mac = 11, a_mac = 22, b_mac = 33;
constexpr std::uint32_t a_owner = 2, b_owner = 3;

/// A full root and two box readers, A and B. Either reader can be cut off from the root, and rebooted.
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
        const tet::Setup setup{.name = "trucks",
                               .revision = 1,
                               .game = _index.name,
                               .entries = {{.mac = a_mac, .class_name = "box"}, {.mac = b_mac, .class_name = "box"}}};
        _setup = _root->library().put(tet::encode(setup));
        _root->library().put(_bytes);

        for (auto* reader : {_a.get(), _b.get()}) {
            reader->library().put(_bytes);
            reader->library().put(tet::encode(setup));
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

        for (auto* reader : {_a.get(), _b.get()})
            reader->library().put(_root->library().read(session));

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

    /// Long enough for the root to commit what the readers journaled, and for them to learn it.
    void settle() {
        run(_now + 40'000);
    }

    void reboot_a() {
        _a.reset();
        boot(_a, _a_flash, a_mac);
        _a->poll(_now);
        require(_a->status() == tet::test::Node::Status::Loaded);
    }

    std::uint32_t run_id() const {
        return static_cast<std::uint32_t>(_root->device().state().run);
    }

    bayou::ProxyHost::Tap tap(tet::test::Node& reader, bayou::CardSession& card, const std::string& input) {
        return reader.tap(card, input, _now);
    }

    std::vector<bayou::CardReports::Event> reports(std::uint32_t card) const {
        return _root->card_reports()->card(card);
    }

  private:
    void boot_root() {
        auto services = bayou::file_root_services(_directory, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                               .total_arena_bytes = bayou::SessionGame::arena_bytes});
        _root = std::make_unique<tet::test::Node>(
            _root_flash.storage(), root_mac, "laptop", 184, true, [this] { return ++_nonce; }, tet::RootType::Full,
            services);
        _root->send = _root->send_nearby = [this](const auto& packet) {
            if (_a_linked)
                _a->receive(root_mac, packet, _now);

            if (_b_linked)
                _b->receive(root_mac, packet, _now);
        };
    }

    void boot(std::unique_ptr<tet::test::Node>& reader, Flash& flash, std::uint64_t mac) {
        reader = std::make_unique<tet::test::Node>(flash.storage(), mac, "reader", 184, false, [mac] { return mac; });
        reader->send = reader->send_nearby = [this, mac](const auto& packet) {
            if (mac == a_mac ? _a_linked : _b_linked)
                _root->receive(mac, packet, _now);
        };
    }
};

/// The build's card layout for the example truck, and the reasons a package or setup is refused.
void package_carries_the_card_layout(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    require(index.classes.size() == 2 && index.classes[0].name == "box" && !index.classes[0].proxy);
    const auto& truck = index.classes[1].proxy;
    require(truck.has_value());
    // Events by name: inspect (state only), load, unload, visit.
    require(*truck == tet::PackageIndex::Proxy{.hosts = 1,
                                               .first_page = 4,
                                               .pages = 97,
                                               .ring = 12,
                                               .fields = 3,
                                               .targets = 1,
                                               .entry_words = 3,
                                               .recorded = 0b1110});
    require(truck->used_pages() == 7 + 2 * 8 + 12 * 6);

    // A proxied class needs a hosting board class, and cannot be the singleton.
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
    require(refused([](auto& s) { s.classes[1].proxy->hosts = 2; }));
    require(refused([](auto& s) { s.classes[1].proxy->hosts = 4; }));
    require(refused([](auto& s) { s.classes[1].proxy->ring = 13; }));
    require(refused([](auto& s) { s.classes[1].proxy->entry_words = 6; }));
    require(refused([](auto& s) { s.classes[1].singleton = true; }));
    require(!refused([](auto& s) { s.classes[1].proxy->ring = 11; }));

    // A setup cannot assign a proxied class to a board.
    const tet::Setup setup{
        .name = "wrong", .revision = 1, .game = index.name, .entries = {{.mac = 5, .class_name = "truck"}}};
    const auto problems = tet::validate_setup(index, setup, 1, {});
    require(problems.size() == 1 && problems[0].code == tet::SetupProblem::Code::ProxiedClass);
}

/// Card checks below the tap: unsupported, undersized, locked, blank, wrong run, layout and UID, and slot conflicts.
void card_store_checks_cards(const std::string& packages) {
    const auto index = tet::decode_package_index(tet::test::read_package(packages, "trucks"));
    const auto layout = *index.classes[1].proxy;
    const std::array<std::uint32_t, 4> state{0, 0, 0, 0};
    Commit commit;
    bayou::CardImage image;

    FakeCard blank;
    require(bayou::CardStore(blank, layout, 2, 9).load(image) == Status::Blank);

    FakeCard unsupported;
    unsupported._page_count = 0;
    require(bayou::CardStore(unsupported, layout, 2, 9).provision(1, state, commit) == Status::Unsupported);

    // An NTAG213 has 45 pages; the layout needs pages 4 to 98.
    FakeCard small;
    small._page_count = 45;
    require(bayou::CardStore(small, layout, 2, 9).provision(1, state, commit) == Status::Undersized);

    FakeCard locked;
    locked._pages[2] = {0, 0, 0x10, 0};
    require(bayou::CardStore(locked, layout, 2, 9).provision(1, state, commit) == Status::Locked);

    FakeCard card;
    require(bayou::CardStore(card, layout, 2, 9).provision(1, state, commit) == Status::Ok &&
            commit == Commit::Committed);
    require(bayou::CardStore(card, layout, 2, 9).load(image) == Status::Ok);
    require(image.header.card == 1 && image.slot.revision == 1 && image.slot.events == 0 && image.slot.pending == 0);

    // Provisioning twice in one run could resurrect consumed state.
    require(bayou::CardStore(card, layout, 2, 9).provision(1, state, commit) == Status::Provisioned);
    require(bayou::CardStore(card, layout, 2, 10).load(image) == Status::WrongRun);
    require(bayou::CardStore(card, layout, 1, 9).load(image) == Status::WrongLayout);

    auto other_layout = layout;
    other_layout.ring = 11;
    require(bayou::CardStore(card, other_layout, 2, 9).load(image) == Status::WrongLayout);

    // A copy of the pages on a card with another UID.
    FakeCard copy(0x77);
    copy._pages = card._pages;
    require(bayou::CardStore(copy, layout, 2, 9).load(image) == Status::WrongCard);

    // Two slots claiming one revision with different contents.
    require(bayou::CardStore(card, layout, 2, 9).load(image) == Status::Ok);
    auto twin = image.slot;
    twin.state[0] = 5;
    require(bayou::CardStore(card, layout, 2, 9).commit(image, twin) == Commit::Committed);
    require(bayou::CardStore(card, layout, 2, 9).load(image) == Status::Conflict);

    // A new run provisions the card again.
    require(bayou::CardStore(card, layout, 2, 10).provision(1, state, commit) == Status::Ok &&
            commit == Commit::Committed);
    require(bayou::CardStore(card, layout, 2, 10).load(image) == Status::Ok && image.slot.revision == 1);
}

/// One card moves A, B, A: state travels on the card, and the root holds each event once.
void card_moves_between_readers(Field& field) {
    FakeCard card;
    Commit commit;
    require(field.a().provision_card(card, "truck", 7, commit) == Status::Ok && commit == Commit::Committed);

    auto tap = field.tap(field.a(), card, "load");
    require(tap.outcome == Outcome::Committed && tap.card_id == 7 && tap.number == 1 && tap.reported);
    require(tap.slot.state[0] == 2 && tap.slot.pending == 1);
    field.settle();
    auto reports = field.reports(7);
    require(reports.size() == 1 && reports[0].report.host == a_owner && reports[0].reporter == a_owner);
    require(reports[0].report.payload[0] == 2 && reports[0].report.payload[1] == 2 &&
            reports[0].report.payload[2] == a_owner);

    // B never heard of event 1 being confirmed: it reports it again, and the root keeps one copy.
    tap = field.tap(field.b(), card, "unload");
    require(tap.outcome == Outcome::Committed && tap.number == 2 && tap.re_reported == 1 && tap.confirmed == 0);
    require(tap.slot.state[0] == 0 && tap.slot.state[1] == 2 && tap.slot.pending == 3);

    // Back at A: the root confirmed event 1 to A, so its ring entry is freed; event 2 is new to A.
    tap = field.tap(field.a(), card, "visit");
    require(tap.outcome == Outcome::Committed && tap.number == 3 && tap.confirmed == 1 && tap.re_reported == 1);
    require(tap.slot.state[3] == 1 && tap.slot.pending == 0b110);

    // A state-only event takes a number but no ring entry.
    tap = field.tap(field.a(), card, "inspect");
    require(tap.outcome == Outcome::Committed && tap.number == 4 && tap.reported && tap.slot.pending == 0b110);
    require(tap.slot.state[2] == 1);

    // A guard that fails refuses the event and changes nothing.
    tap = field.tap(field.a(), card, "unload");
    require(tap.outcome == Outcome::Refused && tap.slot.events == 4);

    field.settle();
    reports = field.reports(7);
    require(reports.size() == 4);

    for (std::uint32_t i = 0; i < 4; ++i)
        require(reports[i].report.number == i + 1 && reports[i].report.card == 7);

    require(reports[1].report.host == b_owner && reports[2].report.host == a_owner);
    require(reports[0].report.recorded && !reports[3].report.recorded);
    require(field.root().card_reports()->counts().duplicates == 2);
    require(field.root().card_reports()->counts().conflicts == 0);

    // B learns its reports of events 1 and 2 are committed; event 3 is new to B.
    tap = field.tap(field.b(), card, "");
    require(tap.outcome == Outcome::NoEvent && tap.confirmed == 1 && tap.re_reported == 1);
    field.settle();
    tap = field.tap(field.b(), card, "");
    require(tap.confirmed == 1 && tap.slot.pending == 0);
    require(field.reports(7).size() == 4 && field.root().card_reports()->counts().conflicts == 0);
}

/**
 * The card leaves during each write of a tap. Before the commit page the previous state stands and nothing is
 * reported; on the commit page the tap is ambiguous, and the next reader finds out which state stands and reports the
 * event exactly when it is on the card.
 */
void card_leaves_during_every_write(Field& field) {
    // A recorded event writes its ring entry (3 payload words, number, host, checksum), then 4 state words, the
    // revision, event count and pending mask, and the checksum page last: 14 writes.
    constexpr std::size_t writes = 6 + 8;
    std::uint32_t id = 100;
    std::size_t landed = 0;

    for (std::size_t step = 0; step < writes; ++step) {
        for (const auto how : {FakeCard::Leave::Before, FakeCard::Leave::Landed, FakeCard::Leave::Torn}) {
            const auto card_id = id++;
            FakeCard card;
            Commit commit;
            require(field.a().provision_card(card, "truck", card_id, commit) == Status::Ok);
            card.leave_after(step, how);
            const auto tap = field.tap(field.a(), card, "load");
            const auto last = step == writes - 1;
            require(tap.outcome == (last ? Outcome::Ambiguous : Outcome::NotCommitted) && !tap.reported);

            // Presented again at B, which runs no event of its own.
            card.present();
            const auto next = field.tap(field.b(), card, "");
            const auto on_card = last && how == FakeCard::Leave::Landed;
            require(next.outcome == Outcome::NoEvent && next.slot.events == (on_card ? 1u : 0u));
            require(next.slot.state[0] == (on_card ? 2u : 0u) && next.re_reported == (on_card ? 1u : 0u));
            landed += on_card;
        }
    }

    require(landed == 1);
    field.settle();

    for (std::uint32_t card = 100; card < id; ++card) {
        const auto reports = field.reports(card);
        const auto expected = card == 100 + 3 * (writes - 1) + 1;
        require(reports.size() == (expected ? 1u : 0u));

        if (expected)
            require(reports[0].report.host == a_owner && reports[0].reporter == b_owner);
    }
}

/// A reader commits the card and loses power before journaling: the next reader reports the event for it.
void reader_dies_before_its_report(Field& field, const std::string& packages) {
    FakeCard card;
    Commit commit;
    require(field.a().provision_card(card, "truck", 200, commit) == Status::Ok);

    // A's proxy, as it was when power failed: its journal append never happens.
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    bayou::ProxyHost dying(field._index, code, 0, "reader", field.run_id(), a_owner);
    const auto tap = dying.tap(card, "visit", {.now = field._now, .game = 0}, true, *field.a().owner(a_owner),
                               [](const auto&) { return std::optional<std::uint32_t>(); });
    require(tap.outcome == Outcome::Committed && tap.number == 1 && !tap.reported);

    const auto next = field.tap(field.b(), card, "");
    require(next.re_reported == 1 && next.slot.events == 1);
    field.settle();
    const auto reports = field.reports(200);
    require(reports.size() == 1 && reports[0].report.host == a_owner && reports[0].reporter == b_owner);
    require(reports[0].report.payload[0] == 4);
}

/**
 * Cut off from the root, a reader fills the card's ring; the card refuses further recorded events until a reader
 * learns the root has committed their reports. A reboot in between keeps what the reader reported.
 */
void ring_fills_until_confirmed(Field& field) {
    FakeCard card;
    Commit commit;
    require(field.a().provision_card(card, "truck", 300, commit) == Status::Ok);
    field._a_linked = false;

    for (std::uint32_t i = 1; i <= 12; ++i) {
        const auto tap = field.tap(field.a(), card, "visit");
        require(tap.outcome == Outcome::Committed && tap.number == i && tap.reported);
    }

    auto tap = field.tap(field.a(), card, "visit");
    require(tap.outcome == Outcome::RingFull && tap.slot.events == 12 && tap.slot.pending == 0xfff);

    // State-only events still run.
    tap = field.tap(field.a(), card, "inspect");
    require(tap.outcome == Outcome::Committed && tap.number == 13);

    // After a reboot, A still knows it reported every pending entry: it reports none of them again.
    field.reboot_a();
    tap = field.tap(field.a(), card, "");
    require(tap.outcome == Outcome::NoEvent && tap.re_reported == 0 && tap.confirmed == 0);

    // A's link backs off while it is cut off, so the root may take a few minutes to hear it again.
    field._a_linked = true;
    const auto& history = *field.a().owner(a_owner);
    field.run_until([&] { return history.progress().committed == history.progress().received[1]; }, 600'000);
    tap = field.tap(field.a(), card, "visit");
    require(tap.outcome == Outcome::Committed && tap.confirmed == 12 && tap.number == 14 && tap.slot.pending == 1);
    require(tap.slot.state[3] == 13);
    field.settle();
    require(field.reports(300).size() == 14);
    // Only card 7's copies are duplicates: events 1 and 2 reported again by B and A, and event 3 by B.
    require(field.root().card_reports()->counts().duplicates == 3);
}

/// Paused runs no event; another run's card, an unknown card and a reader without hosted classes refuse.
void refusals(Field& field) {
    FakeCard card;
    Commit commit;
    require(field.a().provision_card(card, "truck", 400, commit) == Status::Ok);

    // The root has no class of its own, so it hosts no card.
    require(field.tap(field.root(), card, "load").outcome == Outcome::NotHosted);

    FakeCard blank(0x01);
    const auto tap = field.tap(field.a(), blank, "load");
    require(tap.outcome == Outcome::Rejected && tap.card == Status::Blank);

    // The card game does not allow pausing; Device::pause stands in for the pause a root restart makes.
    field.root().device().pause(field._now);
    field.run(field._now + 2000);
    require(field.tap(field.a(), card, "load").outcome == Outcome::NoEvent);
    field.root().start(field._now);
    field.run(field._now + 2000);
    require(field.tap(field.a(), card, "load").outcome == Outcome::Committed);

    // A new run: the card belongs to the old one, and is provisioned again only explicitly.
    field.new_session();
    field.root().start(field._now);
    field.run(field._now + 2000);
    const auto old = field.tap(field.a(), card, "load");
    require(old.outcome == Outcome::Rejected && old.card == Status::WrongRun);
    require(field.a().provision_card(card, "truck", 400, commit) == Status::Ok && commit == Commit::Committed);
    require(field.tap(field.b(), card, "load").outcome == Outcome::Committed);
}

/// What a reader holds for proxied classes besides its own session, on the host.
void reader_memory(const std::string& packages) {
    const auto bytes = tet::test::read_package(packages, "trucks");
    const auto index = tet::decode_package_index(bytes);
    const auto code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(bytes.data()) + range.offset, range.size);
    };
    const auto before = heap::held;
    heap::peak = heap::held;
    auto host = std::make_unique<bayou::ProxyHost>(index, code, 0, "reader", 1, 2);
    const auto loading_peak = heap::peak - before;
    const auto resident = heap::held - before;
    std::cout << "reader proxy (host, " << sizeof(void*) * 8 << "-bit): ProxyHost " << sizeof(bayou::ProxyHost)
              << " B, resident with the truck class " << resident << " B, loading peak " << loading_peak << " B (arena "
              << bayou::ProxyHost::arena_bytes << " B); CardImage on the stack " << sizeof(bayou::CardImage) << " B\n";
    require(resident < bayou::ProxyHost::arena_bytes + 16 * 1024);
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2);
    const std::string packages = argv[1];
    package_carries_the_card_layout(packages);
    card_store_checks_cards(packages);
    reader_memory(packages);

    const auto directory = std::filesystem::temp_directory_path() / ("tet-proxy-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    {
        Field field(packages, directory);
        card_moves_between_readers(field);
        card_leaves_during_every_write(field);
        reader_dies_before_its_report(field, packages);
        ring_fills_until_confirmed(field);
        refusals(field);
    }

    std::filesystem::remove_all(directory);
    std::cout << "proxied cards, reader reports and the root's card view passed\n";
}
