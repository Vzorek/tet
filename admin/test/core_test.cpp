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
