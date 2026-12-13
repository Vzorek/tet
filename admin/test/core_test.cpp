#include "bricks/admin/store.hpp"
#include <cassert>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <unistd.h>
using namespace bricks::admin;
int main() {
    auto unicode = execute("", "op=save-setup&revision=0&id=&name=%C5%BDelva&game=demo&assignments=");
    assert(unicode.status == 200 && unicode.body.find("Želva") != std::string::npos);
    assert(execute("", "op=save-setup&revision=0&id=&name=%C0%AF&game=demo&assignments=").status == 400);
    auto fresh = execute("", "op=list");
    assert(fresh.status == 200 && !fresh.changed);
    auto setup = execute("", "op=save-setup&revision=0&id=&name=Forest&game=demo&assignments=020000000001");
    assert(setup.changed);
    auto conflict = execute(setup.snapshot, "op=save-setup&revision=0&id=&name=Lost&game=demo&assignments=");
    assert(conflict.status == 409 && !conflict.changed);
    auto session = execute(setup.snapshot, "op=create-session&revision=1&name=Round&seed=42&setup=setup-1");
    assert(session.changed);
    auto edited = execute(session.snapshot,
                          "op=save-setup&revision=2&id=setup-1&name=Changed&game=other&assignments=020000000002");
    assert(edited.changed);
    assert(edited.body.find("Forest") != std::string::npos && edited.body.find("Changed") != std::string::npos);
    // Map icons: kept with the setup and the sessions made from it, kept over the setup's saves, never in what the root gets.
    auto marked = execute(edited.snapshot, "op=save-icons&revision=3&id=setup-1&icons=020000000002+flag+%23d0312d%0A020000000003+skull+%23000000");
    assert(marked.changed && marked.snapshot.starts_with("4241444d494e3130"));
    assert(marked.body.find("\"icons\":\"020000000002 flag #d0312d\\u000a020000000003 skull #000000\"") != std::string::npos);
    auto resaved = execute(marked.snapshot, "op=save-setup&revision=4&id=setup-1&name=Changed&game=other&assignments=020000000002");
    assert(resaved.changed && resaved.body.find("020000000003 skull") != std::string::npos);
    auto again = execute(resaved.snapshot, "op=create-session&revision=5&name=Again&seed=1&setup=setup-1");
    auto sessions = again.body.substr(again.body.find("\"sessions\""));
    // Both sessions of setup-1 have them: the one made before and the new one.
    assert(sessions.find("skull") != sessions.rfind("skull"));
    auto plain = execute(again.snapshot, "op=save-icons&revision=6&id=setup-1&icons=");
    assert(plain.changed && plain.body.find("skull") == std::string::npos);
    assert(execute(again.snapshot, "op=export-setup&revision=6&id=setup-1").artifact ==
           execute(plain.snapshot, "op=export-setup&revision=7&id=setup-1").artifact);
    for (auto invalid : {"icons=020000000002+flag", "icons=020000000002+Flag+%23d0312d", "icons=020000000002+flag+%23D0312D",
                         "icons=0200000000+flag+%23d0312d", "icons=020000000002+flag+%23d0312d+x",
                         "icons=020000000002+flag+%23d0312d%0A020000000002+star+%23000000"})
        assert(execute(marked.snapshot, std::string("op=save-icons&revision=4&id=setup-1&") + invalid).status == 400);
    assert(execute(marked.snapshot, "op=save-icons&revision=4&id=missing&icons=").status == 400);

    // The app's test sessions do not fill the workspace: a played session goes with `runs=1`, and a setup no session was made
    // from goes too. The limits stay: 16 setups, 32 sessions.
    {
        const auto at = [](const Result& r) {
            const auto from = r.body.find("\"revision\":") + 11;
            return std::to_string(std::stoul(r.body.substr(from)));
        };
        auto full = execute("", "op=save-setup&revision=0&id=&name=Test&game=demo&assignments=");
        for (int i = 0; i < 32; ++i) {
            auto made = execute(full.snapshot, "op=create-session&revision=" + at(full) + "&name=Run&seed=1&setup=setup-1");
            assert(made.status == 200);
            full = made;
        }
        assert(execute(full.snapshot, "op=create-session&revision=" + at(full) + "&name=Run&seed=1&setup=setup-1").status == 400);
        auto exported = execute(full.snapshot, "op=export-session-setup&revision=" + at(full) + "&id=session-2");
        auto played = execute(full.snapshot, "op=record-session&revision=" + at(full) + "&id=session-2&root=020000000001&"
                                             "session=00000001&game=0000000000000001&content=" + exported.artifact);
        assert(played.status == 200);
        const auto revision = at(played);
        assert(execute(played.snapshot, "op=delete-session&revision=" + revision + "&id=session-2").status == 400);
        assert(execute(played.snapshot, "op=delete-session&revision=" + revision + "&id=session-2&runs=0").status == 400);
        assert(execute(played.snapshot, "op=delete-session&revision=" + revision + "&id=missing&runs=1").status == 400);
        auto dropped = execute(played.snapshot, "op=delete-session&revision=" + revision + "&id=session-2&runs=1");
        assert(dropped.status == 200 && dropped.body.find("\"session-2\"") == std::string::npos);
        auto room = execute(dropped.snapshot, "op=create-session&revision=" + at(dropped) + "&name=Run&seed=1&setup=setup-1");
        assert(room.status == 200);

        // Setups: a 17th is refused; one that a session was made from stays, one that none was goes.
        auto setups = room;
        for (int i = 2; i <= 16; ++i) {
            setups = execute(setups.snapshot, "op=save-setup&revision=" + at(setups) + "&id=&name=S&game=demo&assignments=");
            assert(setups.status == 200);
        }
        assert(execute(setups.snapshot, "op=save-setup&revision=" + at(setups) + "&id=&name=S&game=demo&assignments=").status == 400);
        assert(execute(setups.snapshot, "op=delete-setup&revision=" + at(setups) + "&id=setup-1").status == 400);
        assert(execute(setups.snapshot, "op=delete-setup&revision=" + at(setups) + "&id=missing").status == 400);
        const auto list = setups.body.substr(0, setups.body.find("\"sessions\""));
        const auto last = list.rfind("\"id\":\"setup-");
        const auto unused = list.substr(last + 6, list.find('"', last + 6) - last - 6);
        auto gone = execute(setups.snapshot, "op=delete-setup&revision=" + at(setups) + "&id=" + unused);
        assert(gone.status == 200 && gone.body.find("\"" + unused + "\"") == std::string::npos);
        assert(execute(gone.snapshot, "op=save-setup&revision=" + at(gone) + "&id=&name=S&game=demo&assignments=").status == 200);
    }

    auto corrupt = edited.snapshot;
    corrupt[30] = corrupt[30] == '0' ? '1' : '0';
    assert(execute(corrupt, "op=list").status == 500);
    for (auto invalid :
         {"op=create-session&revision=0&name=x&seed=1&setup=missing",
          "op=save-setup&revision=0&id=&name=x&game=y&assignments=FFFFFFFFFFFF",
          "op=save-setup&revision=0&id=&name=x&game=y&assignments=020000000001%0A020000000001",
          // A device row names at most one class, which the device plays instead of the one it declares.
          "op=save-setup&revision=0&id=&name=x&game=y&assignments=020000000001+scout+rider", "op=list&op=list"})
        assert(execute("", invalid).status == 400);

    auto dir = std::filesystem::temp_directory_path() / ("bricks-admin-test-" + std::to_string(getpid()));
    std::filesystem::remove_all(dir);
    {
        FileStore file(dir);
        assert(
            file.transact("op=save-setup&revision=0&id=&name=Disk&game=demo&assignments=020000000001").changed);
        bool refused = false;
        try {
            FileStore second(dir);
        } catch (...) {
            refused = true;
        }

        assert(refused);
    }

    {
        FileStore file(dir);
        auto loaded = file.transact("op=list");
        assert(loaded.status == 200 && loaded.body.find("Disk") != std::string::npos);
    }

    {
        std::filesystem::create_directory(dir / "workspace.bin.tmp");
        FileStore file(dir);
        auto failed = file.transact("op=save-setup&revision=1&id=setup-1&name=NotSaved&game=demo&assignments=");
        assert(failed.status == 503 && !failed.changed);
        auto retained = file.transact("op=list");
        assert(retained.body.find("Disk") != std::string::npos && retained.body.find("NotSaved") == std::string::npos);
    }

    {
        std::ofstream out(dir / "workspace.bin");
        out << "corrupt";
    }

    {
        FileStore file(dir);
        assert(file.transact("op=list").status == 500);
    }

    std::filesystem::remove_all(dir);
    std::cout << "Core validation, snapshots, conflicts, corruption and disk restart passed\n";
}
