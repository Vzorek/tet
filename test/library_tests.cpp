#include "bricks/tet/library.hpp"
#include "bricks/tet/replicator.hpp"
#include "support/cache_packages.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <span>
#include <source_location>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <unistd.h>

using namespace bricks::tet;

namespace {

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

bool throws(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception&) {
        return true;
    }

    return false;
}

std::string hex(std::string_view text) {
    const auto digest = sha256({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    std::string out;

    for (const auto byte : digest) {
        constexpr char digits[] = "0123456789abcdef";
        out += digits[byte >> 4];
        out += digits[byte & 15];
    }

    return out;
}

/// A distinct valid game: the beacon with another revision.
std::vector<std::uint8_t> beacon(std::uint8_t revision) {
    std::vector<std::uint8_t> out(std::begin(beacon_package::package), std::end(beacon_package::package));
    out[1 + 2 + 2 + std::string_view("beacon").size()] = revision; // After the format version and the name.
    return out;
}

Setup lineup(std::uint16_t number) {
    return {.number = number,
            .name = "evening",
            .game = "beacon",
            .rows = {{.match = Setup::Row::mac_match, .id = 1},
                     {.match = Setup::Row::mac_match, .id = 2, .values = {{.key = 0x80000001u, .value = 1}}}}};
}

/// The library's files in memory, of `blocks` blocks of 4 KiB.
struct Files {
    MemoryFileStore store;

    explicit Files(std::size_t blocks = 32) : store(blocks * 4096) {}

    std::unique_ptr<Library> open() {
        return std::make_unique<Library>(store);
    }
};

void hashes() {
    require(hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty");
    require(hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "abc");
    require(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            "two blocks");
    require(hex(std::string(1'000'000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            "a million times a");

    // The padding boundaries, against values from sha256sum.
    require(hex(std::string(55, 'a')) == "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318", "55");
    require(hex(std::string(56, 'a')) == "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a", "56");
    require(hex(std::string(64, 'a')) == "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb", "64");
}

void objects() {
    auto setup = lineup(3);
    setup.rows[0].values = {{.key = 7, .value = 42}};
    Notes notes{.setup = 3};
    notes.at(5).link = "player";
    notes.at(2).place = Notes::Place{.map = "yard", .x = 10, .y = 20};
    notes.at(2).nickname = "Gate";
    require(decode_setup(encode(setup)) == setup && decode_notes(encode(notes)) == notes, "round trip");
    require(notes.devices.front().id == 2, "devices by ascending MAC");

    for (const auto& bytes : {encode(setup), encode(notes)}) {
        for (std::size_t size = 0; size < bytes.size(); ++size)
            require(throws([&] { validate_object(std::span(bytes).first(size)); }), "every truncation is rejected");

        auto longer = bytes;
        longer.push_back(0);
        require(throws([&] { validate_object(longer); }), "trailing bytes are rejected");
    }

    require(stored_id(encode(setup)) == setup_id(3) && stored_id(encode(notes)) == notes_id(3),
            "a setup and its notes are named by the setup's number");
    require(throws([&] { encode(lineup(0)); }), "a setup's number is from 1");

    auto invalid_values = setup;
    invalid_values.rows[0].values.push_back({.key = 7, .value = 9});
    require(throws([&] { decode_setup(encode(invalid_values)); }), "duplicate setup key rejected");
}

void stores_and_reads() {
    Files flash;
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
    require(setup == setup_id(1), "a setup is stored under its number");
    const auto small = library->put(beacon_package::package);
    const auto large = library->put(radio_line_package::package);
    require(library->put(beacon_package::package) == small && library->items().size() == 3, "stored once");

    const auto check = [&] {
        require(library->items().size() == 3 && decode_setup(library->read(setup)) == lineup(1), "setup");
        require(std::ranges::equal(library->read(small), beacon_package::package), "small game");
        require(std::ranges::equal(library->read(large), radio_line_package::package), "large game");
        require(library->read(large, 990, 1020).size() == 1020 &&
                    std::ranges::equal(library->read(large, 990, 1020),
                                       std::span(radio_line_package::package).subspan(990, 1020)),
                "a range across parts");
        require(library->read(large, std::size(radio_line_package::package) - 5, 100).size() == 5, "short at the end");
    };
    check();
    library = flash.open();
    check();

    require(throws([&] { library->read(1); }), "unknown object");
    require(throws([&] { library->put(std::vector<std::uint8_t>{'G', 1, 2}); }), "malformed object");
    require(throws([&] { library->put(std::vector<std::uint8_t>(Library::max_object_size + 1, 'G')); }), "too large");
    check();
}

void newest_versions() {
    Files flash;
    auto library = flash.open();
    require(!library->newest_game("beacon"), "nothing stored");
    library->put(beacon(3));
    library->put(beacon(9));
    library->put(beacon(5));
    require(library->newest_game("beacon") == object_id(beacon(9)), "highest game revision");

    // A setup under a number used already replaces the one stored there.
    auto setup = lineup(2);
    library->put(encode(setup));
    setup.name = "late";
    library->put(encode(setup));
    require(decode_setup(library->read(setup_id(2))).name == "late" && library->items().size() == 4,
            "the newest setup of a number replaces the one before");
}

void games_are_a_cache() {
    Files flash(12);
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
    const auto notes = library->put(encode(Notes{.setup = 1}));
    const auto pinned = library->put(beacon(200));
    library->pin({pinned});
    const auto favourite = library->put(beacon(201));

    for (std::uint8_t revision = 1; revision < 120; ++revision) {
        library->put(beacon(revision));
        library->touch(favourite);
        require(library->contains(object_id(beacon(revision))), "the new game is stored");

        if (revision % 7 == 0) {
            library = flash.open();
            library->pin({pinned});
        }

        require(library->contains(setup) && library->contains(notes), "setups and notes stay");
        require(library->contains(pinned), "the current game stays");
        require(library->contains(favourite), "a recently used game stays");
    }

    require(!library->contains(object_id(beacon(1))), "unused games are dropped");
    require(std::ranges::equal(library->read(pinned), beacon(200)), "kept objects stay intact through drops");
    require(library->newest_game("beacon") == favourite, "kept objects stay usable");
}

void games_are_dropped_by_last_use() {
    Files flash(12);
    auto library = flash.open();
    const auto first = library->put(beacon(1));
    std::uint8_t revision = 1;

    while (library->contains(object_id(beacon(2))) || revision < 2) {
        library->put(beacon(++revision));
        library->touch(first);
    }

    // Drops from here on must remember that the first game was used late.
    const auto survivors = library->items().size();
    require(library->contains(first) && survivors > 3, "the oldest use is dropped, not the oldest game");

    for (std::size_t i = 0; i + 2 < survivors; ++i) {
        library->put(beacon(++revision));

        if (i == 1)
            library = flash.open();

        require(library->contains(first), "the use order survives drops and restarts");
    }
}

void a_full_library_refuses() {
    Files flash(10);
    auto library = flash.open();
    const auto game = library->put(beacon(1));
    const auto second = library->put(beacon(2));
    std::set<std::uint64_t> pinned{game, second};
    library->pin(pinned);
    bool full = false;

    for (std::uint64_t i = 0; i < 2000 && !full; ++i) {
        const auto before = library->items().size();

        try {
            pinned.insert(library->put(encode(lineup(static_cast<std::uint16_t>(i + 1)))));
            library->pin(pinned);
        } catch (const std::runtime_error&) {
            full = true;
            require(library->items().size() == before, "a refused object changes nothing");
        }
    }

    require(full && library->contains(game), "objects that stay are never dropped for new ones");
    const auto count = library->items().size();
    library = flash.open();
    library->pin(pinned);
    require(library->items().size() == count && std::ranges::equal(library->read(game), beacon(1)), "still intact");

    // Use records must not break a full library.
    const auto other = setup_id(1);
    require(library->contains(other), "the first setup is stored");

    for (int i = 0; i < 3000; ++i) {
        library->touch(game);
        library->touch(second);
        library->touch(other);
    }

    require(library->contains(game) && library->items().size() == count, "touching changes nothing");
}

/// A device whose library has no room for the game it fetches says so once (`Replicator::full`), and fetches it no
/// more until it is required anew.
void a_full_library_stops_fetching() {
    Files served;
    auto root_library = served.open();
    const auto game = root_library->put(beacon(1));
    Files flash(10);
    auto library = flash.open();
    std::set<std::uint64_t> pinned;

    // Setups, pinned, until the library takes no more.
    try {
        for (std::uint16_t number = 1;; ++number) {
            pinned.insert(library->put(encode(lineup(number))));
            library->pin(pinned);
        }
    } catch (const std::runtime_error&) {
    }

    std::uint64_t seed = 1;
    const auto random = [&] { return seed = seed * 6364136223846793005ull + 1442695040888963407ull; };
    Replicator root(*root_library, 0x100, "root", 200, true, random);
    Replicator device(*library, 0x200, "player", 200, false, random);
    device.require({{.id = game}});
    std::size_t wants = 0;
    std::array<std::uint8_t, 200> buffer{};
    std::uint64_t now = 0;

    const auto run = [&](std::uint64_t until) {
        for (; now < until; now += 20) {
            root.update(now);
            device.update(now);

            if (const auto frame = root.poll(now, buffer))
                device.receive(std::span(buffer).first(frame->bytes), now);

            if (const auto frame = device.poll(now, buffer)) {
                wants += buffer[0] == Replicator::want_magic;
                root.receive(std::span(buffer).first(frame->bytes), now);
            }
        }
    };

    run(60'000);
    require(device.full().starts_with("game not stored: library is full") && !library->contains(game),
            "the library's refusal is told");
    const auto asked = wants;
    run(120'000);
    require(wants == asked, "and the game is not fetched again");

    device.require({{.id = game}});
    require(device.full().empty(), "until it is required anew");
}

std::vector<std::uint64_t> ids(const Library& library) {
    std::vector<std::uint64_t> out;

    for (const auto& item : library.items())
        out.push_back(item.id);

    return out;
}

/// Cut the power after every possible number of file changes while storing a game that needs others dropped.
void power_loss_at_any_write() {
    Files flash(12);
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
    std::vector<std::uint64_t> before, after;
    std::uint8_t revision = 0;

    // Find a game that has others dropped.
    while (true) {
        auto trial = flash;
        auto probe = trial.open();
        before = ids(*library);
        probe->put(beacon(revision + 1));
        after = ids(*probe);

        if (after.size() <= before.size())
            break;

        library->put(beacon(++revision));
        require(revision < 100, "a game must be dropped");
    }

    const auto wanted = beacon(revision + 1);
    int cut = 0;
    int partial = 0;

    for (bool failed = true; failed; ++cut) {
        auto crashed = flash;
        auto victim = crashed.open();
        crashed.store.writes_until_failure = cut;
        const bool thrown = throws([&] { victim->put(wanted); });
        failed = crashed.store._off;
        crashed.store.writes_until_failure = -1;
        crashed.store._off = false;
        require(thrown <= failed, "only a power cut fails the put");

        for (const auto& [name, bytes] : crashed.store._files)
            partial += name.ends_with(".new");

        victim = crashed.open();

        for (const auto& [name, bytes] : crashed.store._files)
            require(!name.ends_with(".new"), "what a cut left half written is removed at boot");

        for (const auto id : before) {
            const bool dropped = std::ranges::find(after, id) == after.end();
            require(dropped || victim->contains(id), "nothing is lost but the games being dropped");
        }

        for (const auto id : ids(*victim))
            require(stored_id(victim->read(id)) == id, "no object is ever damaged");

        require(decode_setup(victim->read(setup)) == lineup(1), "the setup survives");
        require(thrown || victim->contains(object_id(wanted)), "a stored game survives a restart");

        victim->put(wanted);
        require(std::ranges::equal(victim->read(object_id(wanted)), wanted), "the library works after a restart");
    }

    require(cut > 3 && partial > 0, "the cuts must cover the drops, the write and the rename");
}

/// The power goes after the new file is written and before it is renamed into place.
void power_loss_before_the_rename() {
    Files flash;
    auto library = flash.open();
    const auto game = library->put(beacon(1));
    library->put(encode(lineup(4)));

    // A new game: write, then rename.
    flash.store.writes_until_failure = 1;
    require(throws([&] { library->put(beacon(2)); }), "the cut is reported");
    flash.store.writes_until_failure = -1;
    flash.store._off = false;
    require(flash.store._files.contains("g-" + detail::hex_number(object_id(beacon(2)), 16) + ".new"),
            "the written file waits for its rename");

    library = flash.open();
    require(!library->contains(object_id(beacon(2))) && library->contains(game), "the game was not stored");
    require(flash.store._files.size() == 3, "the half stored file is gone: a game, a setup and the use order");

    // A setup in place of another: the old one stays whole.
    auto replacement = lineup(4);
    replacement.name = "late";
    flash.store.writes_until_failure = 1;
    require(throws([&] { library->put(encode(replacement)); }), "the cut is reported");
    flash.store.writes_until_failure = -1;
    flash.store._off = false;
    library = flash.open();
    require(decode_setup(library->read(setup_id(4))) == lineup(4), "the old setup stays");

    library->put(encode(replacement));
    library = flash.open();
    require(decode_setup(library->read(setup_id(4))).name == "late", "and is replaced once the power stays");
}

/// Games are dropped least recently used first, by the order saved across restarts; pinned games never.
void drop_order() {
    Files flash(14);
    auto library = flash.open();
    std::vector<std::uint64_t> games;

    // 14 blocks: 2 for LittleFS, 1 for the use order, 3 kept free, so 8 games of a block each.
    for (std::uint8_t revision = 1; revision <= 8; ++revision)
        games.push_back(library->put(beacon(revision)));

    require(library->items().size() == 8, "eight games fit");
    library->pin({games[0]});
    library->touch(games[2]);
    library->touch(games[1]);
    library = flash.open();
    library->pin({games[0]});

    // The order of use now: 3 4 5 6 7 2 1, and 0 pinned.
    const std::vector<std::size_t> expected{3, 4, 5, 6, 7, 2, 1};

    for (std::size_t i = 0; i < expected.size(); ++i) {
        library->put(beacon(static_cast<std::uint8_t>(100 + i)));
        require(!library->contains(games[expected[i]]), "the least recently used game goes first");

        for (std::size_t later = i + 1; later < expected.size(); ++later)
            require(library->contains(games[expected[later]]), "and only it");

        require(library->contains(games[0]), "a pinned game stays");
    }
}

/// The library is the same on a folder of files, as a computer keeps it.
void on_a_folder() {
    char pattern[] = "/tmp/tet-library-XXXXXX";
    require(::mkdtemp(pattern) != nullptr, "a folder for the test");
    const std::string folder = pattern;
    std::uint64_t game = 0;
    {
        DirectoryFileStore store(folder, 32 * 4096);
        Library library(store);
        game = library.put(radio_line_package::package);
        library.put(encode(lineup(2)));
        require(store.free_bytes() < 28 * 4096, "files take blocks");
    }
    {
        DirectoryFileStore store(folder, 32 * 4096);
        Library library(store);
        require(library.items().size() == 2 && std::ranges::equal(library.read(game), radio_line_package::package),
                "kept across a restart");
        require(library.read(game, 990, 1020).size() == 1020, "ranges read from the file");
    }

    for (const auto* name : {"g-", "s-2", "lru"}) {
        const auto path = folder + "/" + (std::string_view(name) == "g-" ? "g-" + detail::hex_number(game, 16) : name);
        ::unlink(path.c_str());
    }

    require(::rmdir(folder.c_str()) == 0, "only the library's files were in the folder");
}

} // namespace

int main() {
    hashes();
    objects();
    stores_and_reads();
    newest_versions();
    games_are_a_cache();
    games_are_dropped_by_last_use();
    a_full_library_refuses();
    a_full_library_stops_fetching();
    power_loss_at_any_write();
    power_loss_before_the_rename();
    drop_order();
    on_a_folder();
    std::cout << "Library tests passed\n";
}
