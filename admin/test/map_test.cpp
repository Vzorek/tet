// Playing-field maps and names tables in the workspace (docs/admin-internals.md,
// docs/admin-internals.md): maps are objects of their own, each with a background image,
// created, listed, read back, renamed, deleted and refused out of bounds; a build's names table is kept per game,
// replaced by a newer one for the same game, and refused when malformed; a BADMIN07 workspace loads without the placements its
// maps had, which are in the setups on the root now; a BADMIN05 or BADMIN06 workspace loads with
// neither and is written in the current format, which loads again whole.
#include "bricks/admin/core.hpp"
#include <cassert>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
using namespace bricks::admin;

namespace {
std::string hex_bytes(std::size_t count, unsigned char fill) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        out += digits[fill >> 4];
        out += digits[fill & 15];
    }

    return out;
}

std::string encoded(std::string_view text) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }

    return out;
}

bool has(const Result& r, std::string_view text) {
    return r.body.find(text) != std::string::npos;
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 3);
    auto fresh = execute("", "op=list");
    assert(has(fresh, "\"maps\":[],\"names\":[]"));

    // A forest map with a PNG.
    const auto png = hex_bytes(1000, 0x89);
    auto forest = execute("", "op=save-map&revision=0&id=&name=Forest&image=" + png + "&image-type=image%2Fpng");
    assert(forest.status == 200 && forest.changed && forest.snapshot.starts_with("4241444d494e3130"));
    assert(has(forest, "{\"id\":\"map-1\",\"name\":\"Forest\",\"image\":{\"type\":\"image/png\",\"size\":1000}"));
    assert(!has(forest, png)); // the listing never carries the bytes
    assert(execute(forest.snapshot, "op=map-image&id=map-1").artifact == png);

    // A second map, without an image, beside it: maps are their own objects, not tied to a setup.
    auto park = execute(forest.snapshot, "op=save-map&revision=1&id=&name=Park&image=none");
    assert(park.changed && has(park, "{\"id\":\"map-2\",\"name\":\"Park\"") && has(park, "\"id\":\"map-1\""));
    assert(execute(park.snapshot, "op=map-image&id=map-2").artifact.empty());

    // Renaming keeps the image; `none` removes it; deleting one map keeps the other.
    auto moved = execute(park.snapshot, "op=save-map&revision=2&id=map-1&name=Old+forest&image=keep");
    assert(moved.changed && execute(moved.snapshot, "op=map-image&id=map-1").artifact == png);
    assert(has(moved, "\"name\":\"Old forest\""));
    auto cleared = execute(moved.snapshot, "op=save-map&revision=3&id=map-1&name=Old+forest&image=none");
    assert(cleared.changed &&
           has(cleared, "{\"id\":\"map-1\",\"name\":\"Old forest\",\"image\":null}"));
    auto deleted = execute(cleared.snapshot, "op=delete-map&revision=4&id=map-1");
    assert(deleted.changed && !has(deleted, "map-1") && has(deleted, "map-2"));
    assert(execute(deleted.snapshot, "op=delete-map&revision=5&id=map-1").status == 400);
    assert(execute(deleted.snapshot, "op=map-image&id=map-1").status == 400);

    // A stale revision conflicts; bad images, no name and an unknown
    // map are refused.
    assert(execute(forest.snapshot, "op=save-map&revision=0&id=map-1&name=F&image=keep").status == 409);
    for (const std::string& invalid :
         std::vector<std::string>{"id=&name=F&image=" + png + "&image-type=image%2Fsvg%2Bxml",
                                  "id=&name=F&image=" + png,
                                  "id=&name=F&image=" + hex_bytes(32769, 1) + "&image-type=image%2Fjpeg",
                                  "id=&name=F&image=abc&image-type=image%2Fpng",
                                  "id=&name=F&image=keep&image-type=image%2Fpng",
                                  "id=&name=&image=keep", "id=map-9&name=F&image=keep"}) {
        auto r = execute("", "op=save-map&revision=0&" + invalid);
        assert(r.status == 400 && !r.changed);
    }

    // At most eight maps.
    std::string eight;
    for (std::uint32_t i = 0; i < 8; ++i) {
        auto r = execute(eight, "op=save-map&revision=" + std::to_string(i) + "&id=&name=M&image=none");
        assert(r.status == 200);
        eight = r.snapshot;
    }

    assert(execute(eight, "op=save-map&revision=8&id=&name=M&image=none").status == 400);

    // A full-size image fits with the rest of the workspace and survives a reload.
    const auto big = hex_bytes(32768, 0xff);
    auto full = execute("", "op=save-map&revision=0&id=&name=F&image=" + big + "&image-type=image%2Fjpeg");
    assert(full.changed && execute(full.snapshot, "op=map-image&id=map-1").artifact == big);

    // A build's names table: kept for its game (the first 16 hex digits of its package's SHA-256), listed, read back,
    // and replaced by a newer table for the same game.
    const std::string digest = "0123456789abcdef" + std::string(48, 'a');
    const std::string table = "TETNAMES1 " + digest + "\nshared 0 hp\nclass 1 pack\nvalue 1 131073 charge\nvalue 1 131074 team\n"
                              "event 1 3 every(1_s,_x)\n"
                              "label 1 131074 0 Red team\nlabel 1 131074 1 Blue\n";
    auto named = execute("", "op=save-names&revision=0&names=" + encoded(table));
    assert(named.status == 200 && named.changed && has(named, "\"names\":[\"0123456789abcdef\"]"));
    assert(execute(named.snapshot, "op=names&game=0123456789abcdef").artifact == table);
    assert(execute(named.snapshot, "op=names&game=0000000000000001").status == 400);
    const auto newer = "TETNAMES1 " + digest +
                       "\nshared 0 hp\nclass 1 pack\nvalue 1 131075 shots\nparam 1 131075 setup\nevent 1 3 drink\n";
    auto replaced = execute(named.snapshot, "op=save-names&revision=1&names=" + encoded(newer));
    assert(replaced.changed && has(replaced, "\"names\":[\"0123456789abcdef\"]"));
    assert(execute(replaced.snapshot, "op=names&game=0123456789abcdef").artifact == newer);
    // Eight are kept. The ninth takes the place of the oldest, but not of the game that is playing; saved again, one is the newest.
    const auto game = [](char n) { return std::string(15, '0') + n; };
    const auto listed_names = [&](std::string_view games) {
        std::string out = "\"names\":[";
        for (const char n : games)
            out += (out.back() == '[' ? "\"" : ",\"") + game(n) + "\"";

        return out + "]";
    };
    Result kept{};
    int n_saved = 0;
    const auto keep = [&](char n, const std::string& more = "") {
        const auto revision = std::to_string(n_saved++);
        kept = execute(kept.snapshot, "op=save-names&revision=" + revision + "&names=" +
                                          encoded("TETNAMES1 " + game(n) + std::string(48, 'a') + "\n") + more);
        assert(kept.changed);
    };
    for (const char n : std::string("12345678"))
        keep(n);

    assert(has(kept, listed_names("12345678")));
    keep('9', "&playing=" + game('1'));
    assert(has(kept, listed_names("13456789")));
    keep('3');
    assert(has(kept, listed_names("14567893")));
    keep('a');
    assert(has(kept, listed_names("4567893a")));
    for (const std::string& invalid :
         std::vector<std::string>{"", "class 1 pack\n", "TETNAMES1 0123\n", "TETNAMES1 " + digest + "\nfield 1 2 x\n",
                                  "TETNAMES1 " + digest + "\nvalue 1 x charge\n",
                                  "TETNAMES1 " + digest + "\nparam 1 131075\n",
                                  "TETNAMES1 " + digest + "\nvalue 1 2 two words\n",
                                  "TETNAMES1 " + digest + "\nclass 256 pack\n",
                                  "TETNAMES1 " + digest + "\nevent 1 drink\n",
                                  "TETNAMES1 " + digest + "\nshared 256 hp\n",
                                  "TETNAMES1 " + digest + "\nlabel 1 2 3\n"}) {
        auto r = execute("", "op=save-names&revision=0&names=" + encoded(invalid));
        assert(r.status == 400 && !r.changed);
    }

    // BADMIN07: the map "Forest", with a device placed and a picture, and "Park".
    const std::string placed =
        "4241444d494e30370200000003000000000000000000000002000000050000006d61702d3106000000466f72657374010000000c0000"
        "00303230303030303030303031c40900008813000009000000696d6167652f706e67020000008950050000006d61702d320400000050"
        "61726b00000000000000000000000000000000056dd97e";
    assert(has(execute(placed, "op=list"), "\"maps\":[{\"id\":\"map-1\",\"name\":\"Forest\",\"image\":{\"type\":\"image/png\","
                                           "\"size\":2}},{\"id\":\"map-2\",\"name\":\"Park\",\"image\":null}]"));

    // BADMIN05 and BADMIN06 have no maps and no names: they load with neither and the next save writes the current
    // format, with what they held.
    for (int i = 1; i < argc; ++i) {
        std::ifstream file(argv[i]);
        std::string old;
        file >> old;
        assert(old.starts_with(i == 1 ? "4241444d494e3035" : "4241444d494e3036"));
        auto listed = execute(old, "op=list");
        assert(listed.status == 200 && has(listed, "\"maps\":[],\"names\":[]"));
        auto saved = execute(old, "op=save-map&revision=2&id=&name=F&image=" + png +
                                      "&image-type=image%2Fpng");
        assert(saved.changed && saved.snapshot.starts_with("4241444d494e3130"));
        auto tabled = execute(saved.snapshot, "op=save-names&revision=3&names=" + encoded(table));
        assert(tabled.changed);

        // Setups, drafts, the map and the names table all come back from what was written.
        auto again = execute(tabled.snapshot, "op=list");
        assert(again.status == 200 && has(again, "\"name\":\"F\",\"image\""));
        assert(has(again, "\"names\":[\"0123456789abcdef\"]") && has(again, "colour=2 truck load=1"));
        assert(i == 1 || (has(again, "name=B source") && has(again, "\"info\":\"duty=2\"")));
        assert(execute(tabled.snapshot, "op=map-image&id=map-3").artifact == png);
        assert(execute(tabled.snapshot, "op=names&game=0123456789abcdef").artifact == table);
    }

    std::cout << "Playing-field maps and names tables passed\n";
}
