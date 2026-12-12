// The live view through RootProxy (docs/admin-internals.md): `live` reads every device, the classes' field descriptions and
// the encounters from a scripted root; `labels` gives the session's game id and class names from its package. A root that
// refuses a query (`TET ERROR`) answers 409 and blocks nothing; a malformed reply blocks the console.
#include "bricks/admin/root.hpp"
#include "../../test/support/runtime_packages.hpp"
#include "bricks/tet/sha256.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <sstream>
#include <deque>
#include <iostream>
#include <map>
#include <string>
#include <thread>
using namespace bricks::admin;
namespace tet = bricks::tet;

namespace {
std::string hex(std::span<const std::uint8_t> bytes) {
    std::string out;
    for (auto byte : bytes) {
        out += "0123456789abcdef"[byte >> 4];
        out += "0123456789abcdef"[byte & 15];
    }

    return out;
}

std::string id(std::uint64_t value) {
    char out[17];
    std::snprintf(out, sizeof out, "%016llx", static_cast<unsigned long long>(value));
    return out;
}

/// A root answering from a table, and serving objects to `read` in 256-byte ranges.
struct ScriptedRoot : RootConsole {
    std::map<std::string, std::string> replies;
    std::map<std::uint64_t, std::vector<std::uint8_t>> objects;
    std::vector<std::string> asked;

    std::string exchange(std::string_view command) override {
        asked.emplace_back(command);
        if (command.starts_with("read ")) {
            std::istringstream in{std::string(command.substr(5))};
            std::string object, offset, count;
            in >> object >> offset >> count;
            const auto& bytes = objects.at(std::stoull(object, nullptr, 16));
            const auto from = std::stoull(offset, nullptr, 16);
            const auto to = std::min<std::size_t>(bytes.size(), from + std::stoull(count, nullptr, 16));
            std::ostringstream reply;
            reply << "TET OK read " << std::hex << bytes.size() << ' '
                  << (from == to ? "-" : hex(std::span(bytes).subspan(from, to - from)));
            return reply.str();
        }

        const auto found = replies.find(std::string(command));
        if (found == replies.end())
            throw std::runtime_error("no reply scripted for " + std::string(command));

        return found->second;
    }
};

const std::string status = "TET STATUS mac=020000000000 root=1 seq=3 session=00000007 setup=0001 game=00000000000000aa "
                           "timeline=0/0B running=1 started=1 error=none";

void live() {
    ScriptedRoot root;
    root.replies = {
        {"status", status},
        // The root, Pat and a card that visited.
        {"device 0", "TET OK device 3 20000000000 0 root 0 0 0 5"},
        {"device 1", "TET OK device 3 20000000003 1 member 15 3e8 0 a,1,20000000001"},
        {"device 2", "TET OK device 3 a0b0c0d0e0f 2 guest 1 - 0 -"},
        {"device 3", "TET OK device 3 0"},
        {"fields 0", "TET OK fields 0 1 0 10003.3.0.3e7"},
        {"fields 1", "TET OK fields 1 3 0 20001.1.0.64,20002.2.0.1,20003.1.0.ffffffffffff"},
        {"fields 2", "TET OK fields 2 0 1 30001.1.0"},
        // Pat entered charger A, a card visited it, then Pat left: read in two replies.
        {"encounters 0", "TET OK encounters 3 1 1.20000000003.20000000001.e.270b,2.a0b0c0d0e0f.20000000001.v.0"},
        {"encounters 2", "TET OK encounters 3 1 3.20000000003.20000000001.l.36b3"},
        {"encounters 3", "TET OK encounters 3 1 -"},
    };
    RootProxy proxy(root);

    auto result = proxy.execute("op=live&since=0");
    if (result.status != 200)
        std::cerr << result.body << "\n";

    assert(result.status == 200);
    const auto& body = result.body;
    assert(body.find("\"observed\":{\"mac\":\"020000000000\"") != std::string::npos);
    assert(body.find("{\"id\":\"020000000003\",\"class\":1,\"kind\":\"member\",\"admitted\":21,\"heard\":1000,"
                     "\"broken\":false,\"values\":[\"10\",\"1\",\"2199023255553\"]}") !=
           std::string::npos);
    assert(body.find("{\"id\":\"0a0b0c0d0e0f\",\"class\":2,\"kind\":\"guest\",\"admitted\":1,\"heard\":null,"
                     "\"broken\":false,\"values\":[]}") != std::string::npos);
    assert(body.find("\"1\":{\"fields\":[{\"code\":131073,\"scope\":\"local\",\"min\":0,\"max\":100},"
                     "{\"code\":131074,\"scope\":\"neighborhood\"") != std::string::npos);
    assert(body.find("\"2\":{\"fields\":[],\"components\":[{\"code\":196609,\"kind\":1,\"slot\":0}]}") !=
           std::string::npos);
    assert(body.find("\"encounters\":{\"newest\":3,\"oldest\":1,\"since\":0,\"entries\":[{\"number\":1,"
                     "\"device\":\"020000000003\",\"neighbor\":\"020000000001\",\"kind\":\"enter\",\"made\":9995},"
                     "{\"number\":2,\"device\":\"0a0b0c0d0e0f\",\"neighbor\":\"020000000001\",\"kind\":\"visit\","
                     "\"made\":0},{\"number\":3,") != std::string::npos);

    // Since the newest: no entries, and no more questions than needed.
    root.asked.clear();
    assert(proxy.execute("op=live&since=3").body.find("\"entries\":[]") != std::string::npos);
    assert(std::count(root.asked.begin(), root.asked.end(), std::string("encounters 3")) == 1);

    // A since past the newest: the root restarted its log.
    root.replies["encounters 9"] = "TET OK encounters 3 1 -";
    assert(proxy.execute("op=live&since=9").status == 409);

    // Malformed requests never reach the console.
    for (const auto* bad : {"op=live", "op=live&since=x", "op=live&since=1&extra=1", "op=labels&since=1"})
        assert(proxy.execute(bad).status == 400);

    // A root without views refuses: 409, and the console stays usable.
    root.replies["device 0"] = "TET ERROR device: no full root's views are loaded";
    const auto refused = proxy.execute("op=live&since=0");
    assert(refused.status == 409 && refused.body.find("no full root's views") != std::string::npos);
    assert(proxy.execute("op=status").status == 200);

    // A malformed reply is uncertain: it blocks the console like any other.
    root.replies["device 0"] = "TET OK device 3 20000000000 0 root";
    const auto broken = proxy.execute("op=live&since=0");
    assert(broken.status == 503 && broken.body.find("\"uncertain\":true") != std::string::npos);
    assert(proxy.execute("op=status").status == 503);

    // A root too slow for the request's overall budget: it stops between exchanges, so 409 and nothing blocked.
    struct SlowRoot : ScriptedRoot {
        std::string exchange(std::string_view command) override {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return ScriptedRoot::exchange(command);
        }
    } slow;
    slow.replies = root.replies;
    slow.replies["device 0"] = "TET OK device 3 20000000000 0 root 0 0 0 5";
    RootProxy slow_proxy(slow, std::chrono::milliseconds(50));
    const auto late = slow_proxy.execute("op=live&since=0");
    assert(late.status == 409 && late.body.find("too slowly") != std::string::npos);
    assert(slow_proxy.execute("op=status").status == 200);
    assert(RootProxy(slow).execute("op=live&since=0").status == 200);

    // No session: nothing to show.
    ScriptedRoot idle;
    idle.replies = {{"status", "TET STATUS mac=020000000000 root=1 seq=0 session=0 setup=0 game=0 running=0 started=0 error=none"}};
    RootProxy idle_proxy(idle);
    assert(idle_proxy.execute("op=live&since=0").status == 409);
}

/// What the root says is wrong reaches the page in its words, quotes and all.
void warnings() {
    ScriptedRoot root;
    root.replies = {{"status", status + " problem=\"a \"b\" c\" warning=\"invariant \"hp\" does not hold: device 020000000003; "
                                        "conflicts: 1\" node_us=5 output={\"a\":\"b\"}"}};
    RootProxy proxy(root);
    const auto told = proxy.execute("op=status");
    assert(told.status == 200 && told.body.find("\"problem\":\"a \\\"b\\\" c\"") != std::string::npos);
    assert(told.body.find("\"warning\":\"invariant \\\"hp\\\" does not hold: device 020000000003; conflicts: 1\"") !=
           std::string::npos);

    for (const auto* rest : {" problem=\"\" warning=\"\" output=null", ""}) {
        root.replies = {{"status", status + rest}};
        assert(proxy.execute("op=status").body.find("\"problem\":\"\",\"warning\":\"\"") != std::string::npos);
    }
}

/// A device that is not the root answers its status, refuses the rest, and becomes the root at `make-root`, bound to what
/// the page saw of it.
void make_root() {
    struct Device : ScriptedRoot {
        bool root = false;

        std::string exchange(std::string_view command) override {
            asked.emplace_back(command);
            if (command == "root 1 now") {
                root = true;
                return "TET OK root 1";
            }

            return "TET STATUS mac=020000000009 root=" + std::string(root ? "1" : "0") +
                   " seq=4 session=00000002 setup=0001 game=00000000000000aa running=1 started=1 error=none";
        }
    } device;

    RootProxy proxy(device);
    const auto seen = proxy.execute("op=status");
    assert(seen.status == 200 && seen.body.find("\"root\":false") != std::string::npos &&
           seen.body.find("\"loaded\":false") != std::string::npos);
    assert(proxy.execute("op=catalog").status == 409);
    assert(proxy.execute("op=pause&mac=020000000009&session=00000002&running=1").status == 409);
    assert(!device.root);

    // What the page saw must still hold.
    assert(proxy.execute("op=make-root&mac=020000000001&session=00000002&running=1").status == 409 && !device.root);

    const auto made = proxy.execute("op=make-root&mac=020000000009&session=00000002&running=1");
    assert(made.status == 200 && made.body.find("\"root\":true") != std::string::npos && device.root);
    assert(std::count(device.asked.begin(), device.asked.end(), "root 1 now") == 1);

    // Already the root, nothing is sent.
    assert(proxy.execute("op=make-root&mac=020000000009&session=00000002&running=1").status == 200);
    assert(std::count(device.asked.begin(), device.asked.end(), "root 1 now") == 1);
    assert(proxy.execute("op=status").body.find("\"loaded\":true") != std::string::npos);
}

void labels() {
    tet::test::PackageSpec spec{.name = "charging", .revision = 3};
    spec.required_root = tet::RootType::Full;
    spec.reconciliation = tet::Reconciliation::Never;
    spec.classes = {{.name = "game", .root = true, .owner_scoped = true, .logic = "x"},
                    {.name = "pack", .owner_scoped = true, .logic = "y"}};
    const auto package = tet::test::encode_package(spec);
    const auto game = tet::object_id(package);

    ScriptedRoot root;
    root.replies = {{"status", "TET STATUS mac=020000000000 root=1 seq=3 session=00000007 setup=0005 game=" + id(game) +
                                   " running=0 started=0 error=none"}};
    root.objects = {{game, package}};
    RootProxy proxy(root);
    const auto result = proxy.execute("op=labels");
    assert(result.status == 200);
    assert(result.body.find("\"labels\":{\"game\":\"" + id(game) + "\",\"name\":\"charging\",\"revision\":3,") !=
           std::string::npos);
    assert(result.body.find("\"classes\":[{\"name\":\"game\",\"guest\":false},{\"name\":\"pack\",\"guest\":false}]") !=
           std::string::npos);
}
} // namespace

int main() {
    live();
    warnings();
    labels();
    make_root();
    std::cout << "Live view and labels passed\n";
}
