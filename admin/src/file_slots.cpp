#include "bricks/admin/journal_store.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <unistd.h>
#include <stdexcept>
namespace bricks::admin {
std::optional<std::string> FileSlots::read(unsigned slot) {
    const auto path = directory_ + "/workspace." + std::to_string(slot);
    FILE* file = fopen(path.c_str(), "rb");
    if (!file) {
        if (errno == ENOENT)
            return {};

        throw std::runtime_error("Cannot read SD workspace slot");
    }

    // Reserve the file's size up front: growing by appends would hold up to three times a
    // full slot while reallocating (docs/platform-hosting.md#esp32-s3--sd).
    std::string bytes;
    if (fseek(file, 0, SEEK_END) == 0) {
        const long size = ftell(file);
        if (size > 0)
            bytes.reserve(std::min<std::size_t>(static_cast<std::size_t>(size), snapshot_limit + 21));

        rewind(file);
    }

    char chunk[1024];
    std::size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        bytes.append(chunk, n);
        if (bytes.size() > snapshot_limit + 20)
            break;
    }

    const bool failed = ferror(file);
    fclose(file);
    if (failed)
        throw std::runtime_error("SD workspace read failed");

    return bytes;
}

void FileSlots::write(unsigned slot, std::string_view bytes) {
    const auto path = directory_ + "/workspace." + std::to_string(slot);
    FILE* file = fopen(path.c_str(), "wb");
    if (!file)
        throw std::runtime_error("Cannot open SD workspace slot");

    bool ok = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    if (fflush(file) || fsync(fileno(file)))
        ok = false;

    if (fclose(file))
        ok = false;

    if (!ok)
        throw std::runtime_error("SD commit failed; outcome uncertain, reload before deciding again");
}
} // namespace bricks::admin
