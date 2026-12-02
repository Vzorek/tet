#include "bricks/chronicler.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <vector>

using bricks::chronicler::Chronicler;

namespace {

constexpr std::size_t flash_bytes = 4 * 4096; // Two metadata sectors and two data sectors.
constexpr std::size_t full_record = 4086;
const std::vector<std::uint8_t> event(full_record, 1);
const std::vector<std::uint8_t> checkpoint(full_record, 2);

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

bool covered(const Chronicler::IterationEntry& entry, std::span<const std::uint8_t> bytes, void*) {
    return entry.handle.entry_id == 1 && bytes.size() == event.size() &&
           std::equal(bytes.begin(), bytes.end(), event.begin());
}

esp_partition_t full_log() {
    esp_partition_t flash(flash_bytes);
    auto log = Chronicler::create(&flash, 1, false);
    require(log.push_preserving(event, true, checkpoint.size(), nullptr, nullptr).has_value(),
            "initial event fits with reserve");
    const auto original = flash.bytes;
    require(!log.push_preserving(event, true, checkpoint.size(), nullptr, nullptr),
            "event cannot consume checkpoint reserve");
    require(flash.bytes == original, "reserve refusal leaves flash untouched");
    require(log.push_preserving(checkpoint, true, 0, nullptr, nullptr).has_value(),
            "reserved sector accepts checkpoint");
    return flash;
}

void protects_live_records_before_overwrite() {
    auto flash = full_log();
    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "full log reopens");
    require(log->mark_disposable(0), "set advisory disposable bit");
    const auto original = flash.bytes;
    require(!log->push_preserving(event, true, 0, nullptr, nullptr), "advisory bit does not authorize overwrite");
    require(!log->push_preserving(event, true, checkpoint.size(), covered, nullptr),
            "permitted overwrite still cannot reserve the protected checkpoint sector");
    require(flash.bytes == original, "refused overwrites leave flash untouched");

    const auto appended = log->push_preserving(event, true, 0, covered, nullptr);
    require(appended && appended->entry_id == 3, "durable coverage permits wrap");
    require(log->size() == 2 && log->entry_id(0) == 2 && log->entry_id(1) == 3,
            "only the covered oldest entry is retired");
}

void survive_interrupted_rollover(bool erase, int cut) {
    auto flash = full_log();
    {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "open before cut");
        (erase ? flash.erases_until_failure : flash.writes_until_failure) = cut;
        try {
            require(log->push_preserving(event, true, 0, covered, nullptr).has_value(), "uninterrupted retry fits");
        } catch (const std::runtime_error&) {
            flash.writes_until_failure = flash.erases_until_failure = -1;
            const auto interrupted = flash.bytes;
            require(!log->push_preserving(event, true, 0, covered, nullptr), "failed log requires reload");
            require(flash.bytes == interrupted, "poisoned retry leaves flash untouched");
        }
    }

    flash.writes_until_failure = flash.erases_until_failure = -1;

    auto restarted = Chronicler::load(&flash, 1, false);
    require(restarted.has_value(), "interrupted log reopens");
    std::size_t checkpoints = 0;
    for (std::size_t index = 0; index < restarted->size(); ++index) {
        if (restarted->entry_id(index) != 2)
            continue;

        std::vector<std::uint8_t> copy(checkpoint.size());
        require(restarted->read(index, copy) == copy.size() && copy == checkpoint, "checkpoint survived the cut");
        ++checkpoints;
    }

    require(checkpoints == 1, "recovery sees the protected checkpoint exactly once");
}

void legacy_push_can_still_wrap() {
    auto flash = full_log();
    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "legacy log reopens");
    log->push(event, true);
    require(log->size() == 2 && log->entry_id(0) == 2 && log->entry_id(1) == 3,
            "legacy push retains rollover behavior");
}

void reload_allows_appending_after_a_failed_write() {
    esp_partition_t flash(flash_bytes);
    {
        auto log = Chronicler::create(&flash, 1, false);
        flash.writes_until_failure = 0;
        bool failed = false;
        try {
            log.push_preserving(event, true, checkpoint.size(), nullptr, nullptr);
        } catch (const std::runtime_error&) {
            failed = true;
        }

        require(failed, "the attempted NOR write failed");
        flash.writes_until_failure = -1;
        require(!log.push_preserving(event, true, checkpoint.size(), nullptr, nullptr), "retry requires a fresh log");
    }

    auto restarted = Chronicler::load(&flash, 1, false);
    require(restarted.has_value(), "reload finds the original empty sector");
    const auto appended = restarted->push_preserving(event, true, checkpoint.size(), nullptr, nullptr);
    require(appended && appended->entry_id == 1, "the durable state is writable again after reload");
}

void retry_checkpoint_in_empty_sealed_head(int cut) {
    esp_partition_t flash(flash_bytes);
    {
        auto log = Chronicler::create(&flash, 1, false);
        require(log.push_preserving(event, true, checkpoint.size(), nullptr, nullptr).has_value(),
                "initial event fits with reserve");
        flash.writes_until_failure = cut;
        bool failed = false;
        try {
            log.push_preserving(checkpoint, true, 0, nullptr, nullptr);
        } catch (const std::runtime_error&) {
            failed = true;
        }

        require(failed, "the attempted checkpoint write failed");
    }

    flash.writes_until_failure = -1;
    auto restarted = Chronicler::load(&flash, 1, false);
    require(restarted && restarted->size() == 1, "only the original event committed");
    const auto interrupted = flash.bytes;
    require(!restarted->push_preserving(event, true, checkpoint.size(), nullptr, nullptr),
            "repair cannot reserve the sector holding the protected event");
    require(flash.bytes == interrupted, "refused repair leaves flash unchanged");
    const auto appended = restarted->push_preserving(checkpoint, true, 0, nullptr, nullptr);
    require(appended && appended->sector == 1 && appended->index == 0 && appended->entry_id == 2,
            "retry uses the original checkpoint slot and identity");
    require(restarted->size() == 2 && restarted->entry_id(0) == 1, "protected event survives repair");
    std::vector<std::uint8_t> copy(event.size());
    require(restarted->read(0, copy) == copy.size() && copy == event, "protected event is unchanged");
    require(restarted->read(1, copy) == copy.size() && copy == checkpoint, "checkpoint is durable");
}

} // namespace

int main() {
    protects_live_records_before_overwrite();
    for (int cut = 0; cut != 30; ++cut)
        survive_interrupted_rollover(false, cut);

    for (int cut = 0; cut != 3; ++cut)
        survive_interrupted_rollover(true, cut);

    reload_allows_appending_after_a_failed_write();
    for (int cut = 0; cut != 8; ++cut)
        retry_checkpoint_in_empty_sealed_head(cut);

    legacy_push_can_still_wrap();
}
