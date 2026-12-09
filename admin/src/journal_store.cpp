#include "bricks/admin/journal_store.hpp"
#include <limits>
#include <stdexcept>
namespace bricks::admin {
namespace {
std::uint32_t checksum(std::string_view bytes) {
    std::uint32_t n = 2166136261;
    for (unsigned char c : bytes)
        n = (n ^ c) * 16777619;

    return n;
}

void put(std::string& out, std::uint64_t n, unsigned count) {
    while (count--) {
        out += static_cast<char>(n);
        n >>= 8;
    }
}

std::uint64_t get(std::string_view s) {
    std::uint64_t n = 0;
    for (std::size_t i = 0; i < s.size(); ++i)
        n |= std::uint64_t(static_cast<unsigned char>(s[i])) << (8 * i);

    return n;
}

struct Record {
    std::uint64_t generation;
    std::string snapshot;
};
std::optional<Record> decode(const std::optional<std::string>& bytes) {
    if (!bytes || bytes->size() < 20 || bytes->size() > 131092 || bytes->substr(0, 8) != "BADMSD01")
        return {};

    std::string_view raw(*bytes);
    if (checksum(raw.substr(0, raw.size() - 4)) != get(raw.substr(raw.size() - 4)))
        return {};

    auto generation = get(raw.substr(8, 8));
    auto snapshot = std::string(raw.substr(16, raw.size() - 20));
    if (!generation || snapshot.empty() || execute(snapshot, "op=list").status != 200)
        return {};

    return Record{generation, snapshot};
}
} // namespace
Result JournalStore::transact(std::string_view command) {
    try {
        auto first = slots_.read(0), second = slots_.read(1);
        auto a = decode(first), b = decode(second);
        if (!a && !b && (first || second))
            throw std::runtime_error("No valid SD workspace generation; preserve media for recovery");

        if (a && b && a->generation == b->generation && a->snapshot != b->snapshot)
            throw std::runtime_error("Conflicting SD workspace generations");

        const bool use_b = b && (!a || b->generation > a->generation);
        auto current = use_b ? b : a;
        auto result = execute(current ? current->snapshot : "", command);
        if (result.status != 200 || !result.changed)
            return result;

        if (current && current->generation == std::numeric_limits<std::uint64_t>::max())
            throw std::runtime_error("SD generation exhausted");

        std::string record = "BADMSD01";
        put(record, current ? current->generation + 1 : 1, 8);
        record += result.snapshot;
        put(record, checksum(record), 4);
        const unsigned target = current ? (use_b ? 0 : 1) : 0;
        slots_.write(target, record);
        if (slots_.read(target) != std::optional<std::string>(record))
            throw std::runtime_error("SD commit readback failed; outcome uncertain");

        result.snapshot.clear();
        return result;
    } catch (const std::exception& e) {
        Result result;
        result.status = 503;
        result.error = e.what();
        return result;
    }
}
} // namespace bricks::admin
