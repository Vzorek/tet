#include "bricks/tet/library.hpp"
#include "support/cache_packages.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <span>
#include <source_location>
#include <stdexcept>
#include <string_view>
#include <vector>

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
    out[2 + 2 + std::string_view("beacon").size()] = revision;
    return out;
}

Setup lineup(std::uint32_t revision) {
    return {.name = "evening",
            .revision = revision,
            .game = "beacon",
            .entries = {{.mac = 1, .class_name = "beacon", .choices = {}},
                        {.mac = 2, .class_name = "beacon", .choices = {{"team", "red"}}}}};
}

struct Flash {
    esp_partition_t first;
    esp_partition_t second;

    explicit Flash(std::size_t sectors = 16) : first(sectors * 4096), second(sectors * 4096) {}

    std::unique_ptr<Library> open() {
        return std::make_unique<Library>(&first, &second);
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
    setup.entries[0].values = {{.key = 7, .value = 42}};
    setup.entries[0].environment = {{.key = 65537, .value = 100}};
    const Session session{.nonce = 1, .game = 2, .setup = 3, .root = 4, .root_type = RootType::Full};
    require(decode_setup(encode(setup)) == setup && decode_session(encode(session)) == session, "round trip");

    for (const auto& bytes : {encode(setup), encode(session)}) {
        for (std::size_t size = 0; size < bytes.size(); ++size)
            require(throws([&] { validate_object(std::span(bytes).first(size)); }), "every truncation is rejected");

        auto longer = bytes;
        longer.push_back(0);
        require(throws([&] { validate_object(longer); }), "trailing bytes are rejected");
    }

    auto old_session = encode(session);
    old_session[1] = 1;
    old_session.pop_back();
    require(decode_session(old_session).root_type == RootType::Mini, "v1 sessions are control-only");
    auto invalid_session = encode(session);
    invalid_session.back() = 2;
    require(throws([&] { decode_session(invalid_session); }), "invalid root role rejected");

    auto invalid_values = setup;
    invalid_values.entries[0].values.push_back({.key = 7, .value = 9});
    require(throws([&] { decode_setup(encode(invalid_values)); }), "duplicate setup key rejected");

    auto twice = setup;
    twice.entries[1].mac = 1;
    require(throws([&] { decode_setup(encode(twice)); }), "a device has one entry");

    require(choices_json({.mac = 1, .class_name = "c", .choices = {{"a", "x\"\\\n"}, {"b", "y"}}}) ==
                R"({"a":"x\"\\\u000a","b":"y"})",
            "escaping");

    const auto game = decode_package(radio_line_package::package);
    const Setup::Entry good{.mac = 1, .class_name = "mast", .choices = {{"site", "creek"}, {"team", "red"}}};
    require(!entry_problem(game, good, "example-button"), "a valid entry");
    require(entry_problem(game, good, "example-sign").has_value(), "no adapter");
    require(entry_problem(game, {.mac = 1, .class_name = "tower", .choices = {}}, "example-button").has_value(),
            "unknown class");
    require(entry_problem(game, {.mac = 1, .class_name = "mast", .choices = {{"team", "red"}}}, "example-button")
                .has_value(),
            "missing choice");
    require(entry_problem(game, {.mac = 1, .class_name = "mast", .choices = {{"site", "creek"}, {"team", "green"}}},
                          "example-button")
                .has_value(),
            "invalid choice");
    require(entry_problem(game, {.mac = 1, .class_name = "mast", .choices = {{"team", "red"}, {"team", "red"}}},
                          "example-button")
                .has_value(),
            "repeated choice");
}

void stores_and_reads() {
    Flash flash;
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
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
    Flash flash;
    auto library = flash.open();
    require(!library->newest_game("beacon") && !library->newest_setup("evening"), "nothing stored");
    library->put(beacon(3));
    library->put(beacon(9));
    library->put(beacon(5));
    library->put(encode(lineup(2)));
    library->put(encode(lineup(1)));
    require(library->newest_game("beacon") == object_id(beacon(9)), "highest game revision");
    require(library->newest_setup("evening") == object_id(encode(lineup(2))), "highest setup revision");
}

void games_are_a_cache() {
    Flash flash(6);
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
    const auto session = library->put(encode(Session{.nonce = 1, .game = 2, .setup = 3, .root = 4}));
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

        require(library->contains(setup) && library->contains(session), "setups and sessions stay");
        require(library->contains(pinned), "the current game stays");
        require(library->contains(favourite), "a recently used game stays");
    }

    require(!library->contains(object_id(beacon(1))), "unused games are dropped");
    require(std::ranges::equal(library->read(pinned), beacon(200)), "kept objects stay intact through compactions");
    require(library->newest_game("beacon") == favourite, "kept objects stay usable");
}

void games_are_dropped_by_last_use() {
    Flash flash(6);
    auto library = flash.open();
    const auto first = library->put(beacon(1));
    std::uint8_t revision = 1;

    while (library->contains(object_id(beacon(2))) || revision < 2) {
        library->put(beacon(++revision));
        library->touch(first);
    }

    // Compactions from here on must remember that the first game was used late.
    const auto survivors = library->items().size();
    require(library->contains(first) && survivors > 3, "the oldest use is dropped, not the oldest game");

    for (std::size_t i = 0; i + 2 < survivors; ++i) {
        library->put(beacon(++revision));

        if (i == 1)
            library = flash.open();

        require(library->contains(first), "the use order survives compactions and restarts");
    }
}

void a_full_library_refuses() {
    Flash flash(4);
    auto library = flash.open();
    const auto game = library->put(beacon(1));
    const auto second = library->put(beacon(2));
    library->pin({game, second});
    bool full = false;

    for (std::uint64_t i = 0; i < 2000 && !full; ++i) {
        const auto before = library->items().size();

        try {
            library->put(encode(Session{.nonce = i, .game = 2, .setup = 3, .root = 4}));
        } catch (const std::runtime_error&) {
            full = true;
            require(library->items().size() == before, "a refused object changes nothing");
        }
    }

    require(full && library->contains(game), "objects that stay are never dropped for new ones");
    const auto count = library->items().size();
    library = flash.open();
    require(library->items().size() == count && std::ranges::equal(library->read(game), beacon(1)), "still intact");

    // Use records must not break a full library.
    const auto other = object_id(encode(Session{.nonce = 0, .game = 2, .setup = 3, .root = 4}));
    require(library->contains(other), "the first session is stored");

    for (int i = 0; i < 3000; ++i) {
        library->touch(game);
        library->touch(second);
        library->touch(other);
    }

    require(library->contains(game) && library->items().size() == count, "touching changes nothing");
}

std::vector<std::uint64_t> ids(const Library& library) {
    std::vector<std::uint64_t> out;

    for (const auto& item : library.items())
        out.push_back(item.id);

    return out;
}

/// Cut the power after every possible number of flash writes while storing a game that needs a compaction.
void power_loss_at_any_write() {
    Flash flash(6);
    auto library = flash.open();
    const auto setup = library->put(encode(lineup(1)));
    auto base = flash;
    std::vector<std::uint64_t> before, after;
    std::uint8_t revision = 0;

    // Only a compaction drops a game.
    do {
        base = flash;
        before = ids(*library);
        library->put(beacon(++revision));
        after = ids(*library);
        require(revision < 100, "a compaction must happen");
    } while (after.size() > before.size());

    const auto wanted = beacon(revision);
    bool failed = true;
    int cut = 0;
    int kept_old = 0;

    for (; failed; ++cut) {
        auto crashed = base;
        auto victim = crashed.open();
        crashed.first.writes_until_failure = crashed.second.writes_until_failure = cut;
        failed = throws([&] { victim->put(wanted); });
        crashed.first.writes_until_failure = crashed.second.writes_until_failure = -1;

        if (failed)
            throws([&] { victim->put(encode(lineup(7))); });

        victim = crashed.open();
        const auto found = ids(*victim);
        kept_old += std::ranges::includes(std::set(found.begin(), found.end()), std::set(before.begin(), before.end()));

        for (const auto id : before) {
            const bool dropped = std::ranges::find(after, id) == after.end();
            require(dropped || victim->contains(id), "nothing is lost but the game being dropped");
        }

        for (const auto id : found)
            require(object_id(victim->read(id)) == id, "no object is ever damaged");

        require(decode_setup(victim->read(setup)) == lineup(1), "the setup survives");
        require(failed || victim->contains(object_id(wanted)), "a stored game survives a restart");

        victim->put(wanted);
        require(std::ranges::equal(victim->read(object_id(wanted)), wanted), "the library works after a restart");
    }

    require(kept_old > 20 && cut > kept_old, "the cuts must cover the copying and what follows it");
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
    power_loss_at_any_write();
    std::cout << "Library tests passed\n";
}
