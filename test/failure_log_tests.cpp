// The failure log: written in turn, once per session and code, torn slots skipped; when full, the oldest sector is
// overwritten and the dropped records counted (docs/storage.md).

#include "bricks/tet/failure_log.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <string>

using bricks::tet::Error;
using bricks::tet::FailureLog;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

std::string detail(const FailureLog::Failure& failure) {
    return std::string(failure.detail.data(), strnlen(failure.detail.data(), failure.detail.size()));
}

void records_survive_and_dedupe() {
    esp_partition_t flash(2 * 4096);
    {
        FailureLog log(&flash);
        require(log.capacity() == 128 && !log.newest() && log.used() == 0 && log.dropped() == 0, "an erased log is empty");
        require(log.record(Error::StorageFull, 7, 1000, "device journal full"), "a failure");
        require(log.record(Error::StorageFull, 7, 2000, "again"), "the same session and code");
        require(log.used() == 1, "is logged once");
        require(log.record(Error::Memory, 7, 3000, std::string(200, 'x')), "a long detail is cut");
    }

    FailureLog again(&flash);
    const auto last = again.newest();
    require(last && last->error == Error::Memory && last->session == 7 && last->uptime_ms == 3000, "the newest survives");
    require(detail(*last) == std::string(FailureLog::detail_size, 'x'), "its detail cut to fit");
    int seen = 0;
    again.each([&](const FailureLog::Failure& failure) {
        require(seen != 0 || detail(failure) == "device journal full", "oldest first");
        ++seen;
    });
    require(seen == 2 && again.used() == 2, "both records");
}

void torn_slot_is_skipped() {
    esp_partition_t flash(4096);
    {
        FailureLog log(&flash);
        flash.writes_until_failure = 1; // the body lands, the commit byte does not
        require(!log.record(Error::Journal, 1, 5, "torn"), "the commit write fails");
        flash.writes_until_failure = -1;
    }

    FailureLog again(&flash);
    require(again.used() == 1 && !again.newest(), "a torn slot is used but holds no failure");
    require(again.record(Error::Clock, 2, 6, "next") && again.newest()->error == Error::Clock, "the next one follows");
}

/// A full log keeps booting and recording: the oldest sector's records give way, and are counted.
void full_log() {
    esp_partition_t flash(2 * 4096);
    FailureLog log(&flash);

    for (std::uint64_t session = 0; session < log.capacity(); ++session)
        require(log.record(Error::Internal, session, 0, "x"), "fills");

    require(log.used() == 128 && log.dropped() == 0, "full, nothing dropped yet");
    require(log.record(Error::Memory, 1000, 0, "newest"), "a full log still records");
    require(log.used() == 65 && log.dropped() == 64, "the oldest sector's 64 records are dropped and counted");
    require(log.newest()->session == 1000 && log.newest()->number == 129, "the newest is the one just written");

    FailureLog again(&flash);
    require(again.dropped() == 64 && again.newest()->session == 1000, "a restart finds the same");
    std::uint64_t expected = 64;
    again.each([&](const FailureLog::Failure& failure) {
        require(failure.session == expected, "oldest first, from the first one kept");
        expected = expected == 127 ? 1000 : expected + 1;
    });
    require(expected == 1001, "all that are left");

    for (std::uint64_t session = 2000; session < 2064; ++session)
        require(again.record(Error::Internal, session, 0, "x"), "goes round");

    require(again.dropped() == 128 && again.newest()->session == 2063, "and drops the next sector in its turn");
    require(FailureLog(&flash).record(Error::Clock, 3000, 0, "y") && FailureLog(&flash).newest()->session == 3000,
            "a restart in the second round goes on after the newest");
}

} // namespace

int main() {
    records_survive_and_dedupe();
    torn_slot_is_skipped();
    full_log();
    std::cout << "failure log passed\n";
}
