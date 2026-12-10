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
// Takes the slot's bytes and keeps them as the snapshot, so a slot is held in memory once.
std::optional<Record> decode(std::optional<std::string> bytes) {
    if (!bytes || bytes->size() < 20 || bytes->size() > snapshot_limit + 20 || bytes->substr(0, 8) != "BADMSD01")
        return {};

    std::string_view raw(*bytes);
    if (checksum(raw.substr(0, raw.size() - 4)) != get(raw.substr(raw.size() - 4)))
        return {};

    const auto generation = get(raw.substr(8, 8));
    Record record{generation, std::move(*bytes)};
    record.snapshot.resize(record.snapshot.size() - 4);
    record.snapshot.erase(0, 16);
    if (!record.generation || record.snapshot.empty() || execute(record.snapshot, "op=list").status != 200)
        return {};

    return record;
}
} // namespace
// Memory: at most one copy of each slot is alive, the slot not chosen is dropped before the
// command runs, and the chosen one before the new record is built (docs/platform-hosting.md).
Result JournalStore::transact(std::string_view command) {
    try {
        auto first = slots_.read(0);
        const bool stored = first.has_value();
        auto a = decode(std::move(first));
        auto second = slots_.read(1);
        const bool stored_second = second.has_value();
        auto b = decode(std::move(second));
        if (!a && !b && (stored || stored_second))
            throw std::runtime_error("No valid SD workspace generation; preserve media for recovery");

        if (a && b && a->generation == b->generation && a->snapshot != b->snapshot)
            throw std::runtime_error("Conflicting SD workspace generations");

        const bool use_b = b && (!a || b->generation > a->generation);
        auto current = std::move(use_b ? b : a);
        a.reset();
        b.reset();
        auto result = execute(current ? std::string_view(current->snapshot) : std::string_view(), command);
        if (result.status != 200 || !result.changed)
            return result;

        if (current && current->generation == std::numeric_limits<std::uint64_t>::max())
            throw std::runtime_error("SD generation exhausted");

        const auto generation = current ? current->generation + 1 : 1;
        const unsigned target = current ? (use_b ? 0 : 1) : 0;
        current.reset();
        std::string record;
        record.reserve(16 + result.snapshot.size() + 4);
        record = "BADMSD01";
        put(record, generation, 8);
        record += result.snapshot;
        std::string().swap(result.snapshot);
        put(record, checksum(record), 4);
        slots_.write(target, record);
        const auto readback = slots_.read(target);
        if (!readback || *readback != record)
            throw std::runtime_error("SD commit readback failed; outcome uncertain");

        return result;
    } catch (const std::exception& e) {
        Result result;
        result.status = 503;
        result.error = e.what();
        return result;
    }
}
} // namespace bricks::admin
