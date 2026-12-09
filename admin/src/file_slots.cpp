#include "bricks/admin/journal_store.hpp"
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

    std::string bytes;
    char chunk[1024];
    std::size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        bytes.append(chunk, n);
        if (bytes.size() > 131092)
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
