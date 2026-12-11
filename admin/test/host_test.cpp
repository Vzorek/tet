#include "bricks/admin/journal_store.hpp"
#include "bricks/admin/stream_console.hpp"
#include "bricks/tet/console_library.hpp"
#include "bricks/tet/sha256.hpp"
#include <cassert>
#include <cstring>
#include <iostream>
#include <deque>
using namespace bricks::admin;
namespace {
struct MemorySlots : Slots {
    std::optional<std::string> slots[2];
    std::size_t cut = SIZE_MAX;
    std::optional<std::string> read(unsigned slot) override {
        return slots[slot];
    }

    void write(unsigned slot, std::string_view bytes) override {
        slots[slot] = bytes.substr(0, cut);
        if (cut < bytes.size())
            throw std::runtime_error("Power loss");
    }
};
std::string hex(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    for (auto byte : bytes) {
        out += "0123456789abcdef"[byte >> 4];
        out += "0123456789abcdef"[byte & 15];
    }

    return out;
}

struct FakeLibrary {
    struct Item {
        std::uint64_t id;
        bricks::tet::ObjectKind kind;
        std::size_t size;
    };
    std::uint64_t _version = 7;
    std::vector<Item> list{{42, bricks::tet::ObjectKind::Game, 3}};
    const auto& items() const {
        return list;
    }

    const Item* find(std::uint64_t id) const {
        return id == 42 ? &list[0] : nullptr;
    }

    std::vector<std::uint8_t> read(std::uint64_t, std::size_t offset, std::size_t count) const {
        const std::vector<std::uint8_t> bytes{1, 2, 3};
        return {bytes.begin() + offset, bytes.begin() + std::min(bytes.size(), offset + count)};
    }
};
} // namespace
int main() {
    MemorySlots memory;
    JournalStore store(memory);
    const std::string save = "op=save-setup&revision=0&id=&name=A&game=test&assignments=020000000001";
    assert(store.transact(save).status == 200);
    const auto first = memory.slots[0];
    auto second = store.transact("op=create-session&revision=1&name=Round&seed=1&setup=setup-1");
    assert(second.status == 200);
    auto length = memory.slots[1]->size();
    for (std::size_t cut = 0; cut < length; ++cut) {
        memory.slots[0] = first;
        memory.slots[1].reset();
        memory.cut = cut;
        assert(store.transact("op=create-session&revision=1&name=Round&seed=1&setup=setup-1").status == 503);
        JournalStore restarted(memory);
        auto recovered = restarted.transact("op=list");
        assert(recovered.status == 200 && recovered.body.find("\"revision\":1") != std::string::npos);
    }

    memory.cut = SIZE_MAX;
    assert(store.transact("op=create-session&revision=1&name=Round&seed=1&setup=setup-1").status == 200);
    assert(JournalStore(memory).transact("op=list").body.find("Round") != std::string::npos);
    memory.slots[0] = "broken";
    memory.slots[1] = "broken";
    assert(store.transact("op=list").status == 503);
    auto setup = execute("", save);
    auto draft = execute(setup.snapshot, "op=create-session&revision=1&name=Round&seed=1&setup=setup-1");
    auto exported = execute(draft.snapshot, "op=export-session-setup&revision=2&id=session-2");
    std::vector<std::uint8_t> frozen;
    for (std::size_t i = 0; i < exported.artifact.size(); i += 2)
        frozen.push_back(std::stoul(exported.artifact.substr(i, 2), nullptr, 16));

    bricks::tet::Session session;
    session.root = 0x020000000001;
    session.game = 1;
    session.setup = bricks::tet::object_id(frozen);
    const auto command = "op=record-session&revision=2&id=session-2&root=020000000001&run=0000000000000001&content=" +
                         exported.artifact + "&artifact=" + hex(bricks::tet::encode(session));
    auto linked = execute(draft.snapshot, command);
    assert(linked.status == 200 && linked.changed);
    assert(execute(linked.snapshot, "op=list").body.find("\"associations\":[{\"root\":\"020000000001\"") !=
           std::string::npos);
    auto duplicate = command;
    duplicate.replace(duplicate.find("revision=2"), 10, "revision=3");
    assert(!execute(linked.snapshot, duplicate).changed);

    // A session takes its setup as that is now, and keeps its runs.
    const auto later = execute(linked.snapshot, "op=save-setup&revision=3&id=setup-1&name=Later&game=forest&assignments=");
    assert(later.status == 200);
    const auto taken = execute(later.snapshot, "op=update-session&revision=4&id=session-2");
    assert(taken.status == 200 && taken.body.find("020000000001") != std::string::npos);
    assert(taken.body.rfind("Later") > taken.body.find("session-2"));
    assert(later.body.rfind("Later") < later.body.find("session-2"));

    // One that has a run is kept; a list of one that has none is empty without it.
    assert(execute(linked.snapshot, "op=delete-session&revision=3&id=session-2").status == 400);
    const auto unused = execute(linked.snapshot, "op=create-session&revision=3&name=Unused&setup=setup-1&seed=1");
    assert(unused.status == 200 && unused.body.find("Unused") != std::string::npos);
    const auto deleted = execute(unused.snapshot, "op=delete-session&revision=4&id=session-3");
    assert(deleted.status == 200 && deleted.body.find("Unused") == std::string::npos);
    assert(execute(deleted.snapshot, "op=delete-session&revision=5&id=session-3").status == 400);

    // Linking a class made a revision of the setup on the root, and a session of it: it goes in place of the one before,
    // which was not played. A setup with other rules, or other than the session's, is refused.
    const auto again = [&](std::uint64_t setup, const bricks::tet::Setup& content) {
        auto next = session;
        next.setup = setup;
        return execute(linked.snapshot,
                       "op=record-session&revision=3&id=session-2&root=020000000001&run=0000000000000002&instead=" +
                           [&] { char id[17]; std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(
                               bricks::tet::object_id(bricks::tet::encode(session)))); return std::string(id); }() +
                           "&content=" + hex(bricks::tet::encode(content)) + "&artifact=" +
                           hex(bricks::tet::encode(next)));
    };
    auto relinked = bricks::tet::decode_setup(frozen);
    ++relinked.revision;
    relinked.devices = {{.id = 0x020000000002, .link = "truck"}};
    const auto relinked_id = bricks::tet::object_id(bricks::tet::encode(relinked));
    const auto replaced = execute(again(relinked_id, relinked).snapshot, "op=list").body;
    assert(replaced.find("0000000000000002\",\"game") != std::string::npos);
    assert(replaced.find("\"run\":\"0000000000000001") == std::string::npos);
    assert(again(relinked_id + 1, relinked).status == 400);
    relinked.game = "other";
    assert(again(bricks::tet::object_id(bricks::tet::encode(relinked)), relinked).status == 400);
    bricks::tet::Words words("share set  2 -5\r x");
    std::string word;
    int slot = 0, amount = 0, bad = 1;
    assert(words >> word >> word >> slot >> amount && word == "set" && slot == 2 && amount == -5);
    assert(!(words >> bad) && bad == 0 && !(words >> word));
    int large = 1;
    unsigned negative = 1;
    assert(!(bricks::tet::Words("4294967297") >> large) && large == 0 && !(bricks::tet::Words("-5") >> negative));
    assert(bricks::tet::Words("+3") >> large && large == 3);
    FakeLibrary library;
    assert(bricks::tet::library_query(library, "games 0 -") == "TET OK games 7 2a 3");
    assert(bricks::tet::library_query(library, "games 1 7") == "TET OK games 7 0 0");
    assert(bricks::tet::library_query(library, "read 2a 1 100") == "TET OK read 3 0203");
    bool rejected = false;
    try {
        bricks::tet::library_query(library, "games 0 6");
    } catch (...) {
        rejected = true;
    }

    assert(rejected);
    rejected = false;
    try {
        bricks::tet::library_query(library, "read 2a 0 101");
    } catch (...) {
        rejected = true;
    }

    assert(rejected);
    std::string reply = "I (42) log\r\nTET OK games 7 2a 3\r\n";
    StreamConsole console([&](bool write, std::uint8_t* bytes, std::size_t size, int) {
        if (write)
            return static_cast<int>(size);

        auto n = std::min<std::size_t>(3, reply.size());
        std::memcpy(bytes, reply.data(), n);
        reply.erase(0, n);
        return int(n);
    });
    assert(console.exchange("games 0 -") == "TET OK games 7 2a 3");

    // A hard error starting between two exchanges prints `TET ERROR <Name>` unsolicited; it is a diagnostic, and
    // the next exchange still reads its own reply, a refusal included.
    reply = "TET ERROR StorageFull\r\nTET STATUS mac=020000000001 error=StorageFull\r\n";
    assert(console.exchange("status") == "TET STATUS mac=020000000001 error=StorageFull");
    reply = "TET ERROR StorageFull\nTET ERROR games: library changed\n";
    assert(console.exchange("games 0 7") == "TET ERROR games: library changed");
    assert(hard_error_line("TET ERROR StorageFull") && !hard_error_line("TET ERROR games: library changed") &&
           !hard_error_line("TET ERROR ") && !hard_error_line("TET OK games 7 2a 3"));
    // A listing's lines come with its reply; a hard error among them is none of them.
    reply = "I (42) log\r\nTET SHARED 0 5\r\nTET ERROR StorageFull\nTET SHARED 1 -2\nTET OK share 3\n";
    std::vector<std::string> lines;
    assert(console.listing("share", lines) == "TET OK share 3");
    assert((lines == std::vector<std::string>{"TET SHARED 0 5", "TET SHARED 1 -2"}));
    reply = "TET OK read 3 0203\n";
    bool unexpected = false;
    try {
        console.exchange("games 0 -");
    } catch (const std::exception&) {
        unexpected = true;
    }

    assert(unexpected); // a stray reply still blocks

    // Putting the console back in step: whatever was still to come for older commands, an older sync's echo included,
    // is passed over; a verb glued to a command that was cut off is not its echo; only the new verb's own refusal is.
    std::string asked, coming = "TET OK start 0\nTET ERROR sync1: unknown command\n" + std::string(9000, 'x') + "\nTET STATUS root=1\n";
    int reopened = 0, answered = 0;
    StreamConsole lost(
        [&](bool write, std::uint8_t* bytes, std::size_t size, int) {
            if (write) {
                asked.assign(reinterpret_cast<char*>(bytes), size - 1);
                coming += answered++ ? "TET ERROR " + asked + ": unknown command\nTET STATUS root=1 seq=2\n"
                                     : "TET ERROR pau" + asked + ": unknown command\n";
                return static_cast<int>(size);
            }

            if (coming.empty())
                return -1;

            auto n = std::min<std::size_t>(size, coming.size());
            std::memcpy(bytes, coming.data(), n);
            coming.erase(0, n);
            return static_cast<int>(n);
        },
        [&] { ++reopened; });
    lost.resync();
    assert(reopened == 1 && answered == 2);
    assert(lost.exchange("status") == "TET STATUS root=1 seq=2");
    std::cout << "SD cut-point recovery, associations, library queries and shared stream transport, hard-error lines passed\n";
}
