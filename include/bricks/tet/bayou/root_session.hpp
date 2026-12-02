#pragma once

#include "bricks/tet/bayou/root_archive.hpp"
#include "bricks/tet/bayou/session.hpp"

namespace bricks::tet::bayou {

using RootJournal = NativeJournal<device_limits::members, device_limits::payload_words, device_limits::checkpoint_bytes,
                                  SessionGame::setup_words, RootArchive>;
static_assert(RootJournal::max_window(device_limits::fields, device_limits::targets, device_limits::seals) ==
              session_window);

namespace detail {
class SessionArchive {
  protected:
    explicit SessionArchive(const std::filesystem::path& path) : m_file(path) {}
    RootArchiveFile m_file;
};
} // namespace detail

/** POSIX full-root history. Every accepted event remains in the archive file. */
class RootSession final : private detail::SessionArchive, public JournalSession<RootJournal> {
    using Store = ArchivedStore<SessionReplica, RootJournal>;

  public:
    RootSession(SessionGame& game, const std::filesystem::path& path, const OwnerSessionConfig& config)
        : SessionArchive(path), JournalSession(game, m_file, config, false), m_store(m_replica, m_journal) {
        if (config.local != config.epoch.authority)
            throw std::runtime_error("root session must be the authority");

        m_replica.bind_archive_lookup(Store::lookup, &m_store);
        recover(config);
    }

    Result submit(const SessionGame::Payload& payload, TimePoint now) override {
        auto result = JournalSession::submit(payload, now);
        if (result == Result::Full && compact() == WriteResult::Accepted)
            result = JournalSession::submit(payload, now);

        return result;
    }

    bool receive(std::uint32_t sender, TimePoint now, std::span<const std::uint8_t> bytes) override {
        advance(now);
        return m_link.receive(m_store, sender, m_now, bytes);
    }

    std::optional<LinkDatagram> poll(TimePoint now, std::span<std::uint8_t> output) override {
        advance(now);
        seal_known_history();
        commit_ready();
        if (m_replica.retained_operations() >= 4)
            compact();

        return m_link.poll(m_store, m_now, output);
    }

  private:
    Store m_store;

    WriteResult compact() {
        return m_journal.compact(m_replica, m_replica.progress().committed, Store::can_forget, &m_store);
    }
};

} // namespace bricks::tet::bayou
