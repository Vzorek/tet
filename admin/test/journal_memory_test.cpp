// Peak heap use of one SD journal transaction at the workspace's limits
// (docs/platform-hosting.md#esp32-s3--sd): a full workspace with a 32 KiB background image,
// saved again with a full-size image command. The ESP32-S3 host allocates all of it in PSRAM and
// checks for 2 MiB at startup, so the transaction must stay well under that.
#include "bricks/admin/journal_store.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string>
using namespace bricks::admin;

namespace {
std::size_t live = 0, peak = 0;
}

void* operator new(std::size_t size) {
    auto* block = static_cast<std::size_t*>(std::malloc(size + sizeof(std::max_align_t)));
    if (!block)
        throw std::bad_alloc();

    *block = size;
    live += size;
    peak = std::max(peak, live);
    return reinterpret_cast<char*>(block) + sizeof(std::max_align_t);
}

void operator delete(void* pointer) noexcept {
    if (!pointer)
        return;

    auto* block = reinterpret_cast<std::size_t*>(static_cast<char*>(pointer) - sizeof(std::max_align_t));
    live -= *block;
    std::free(block);
}

void operator delete(void* pointer, std::size_t) noexcept {
    operator delete(pointer);
}

namespace {
struct MemorySlots : Slots {
    std::optional<std::string> slots[2];
    std::optional<std::string> read(unsigned slot) override {
        return slots[slot];
    }

    void write(unsigned slot, std::string_view bytes) override {
        slots[slot] = bytes;
    }
};

std::string revision(JournalStore& store) {
    auto body = store.transact("op=list").body;
    auto at = body.find("\"revision\":") + 11;
    return body.substr(at, body.find_first_of(",}", at) - at);
}
} // namespace

int main() {
    MemorySlots slots;
    JournalStore store(slots);
    const std::string image(65536, 'f');
    const auto save_image = [&](const std::string& map) {
        return store.transact("op=save-map&revision=" + revision(store) +
                              "&id=" + map + "&name=Field&placements=020000000001+5000+5000&image=" + image + "&image-type=image%2Fjpeg");
    };
    assert(save_image("").status == 200);

    std::string rows;
    for (int d = 1; d <= 32; ++d) {
        char mac[13];
        std::snprintf(mac, sizeof mac, "0200000000%02x", d);
        std::string line = mac;
        for (int k = 0; line.size() < 120; ++k)
            line += "+k" + std::to_string(k) + "%3D" + std::to_string(d);

        rows += line + "%0A";
    }

    for (int i = 0; i < 16; ++i)
        assert(store.transact("op=save-setup&revision=" + revision(store) + "&id=&name=S" + std::to_string(i) +
                              "&game=g&assignments=" + rows)
                   .status == 200);

    Result last;
    for (int i = 0; i < 32; ++i) {
        last = store.transact("op=create-session&revision=" + revision(store) + "&name=R" + std::to_string(i) +
                              "&seed=1&setup=setup-2");
        if (last.status != 200)
            break;
    }

    assert(last.status == 400 && last.error.starts_with("Workspace capacity reached"));
    const auto stored = std::max(slots.slots[0]->size(), slots.slots[1]->size());
    assert(stored > snapshot_limit - 16384);

    // Measure one transaction alone: the command is built before the count starts.
    const auto command = "op=save-map&revision=" + revision(store) +
                         "&id=map-1&name=Field&placements=020000000001+100+100&image=" + image + "&image-type=image%2Fjpeg";
    const auto before = live;
    peak = live;
    auto saved = store.transact(command);
    const auto used = peak - before;
    assert(saved.status == 200);
    std::cout << "journal transaction at the limits: slot " << stored << " bytes, command " << command.size()
              << " bytes, peak " << used << " bytes above the caller's\n";
    assert(used < 1536 * 1024);
}
