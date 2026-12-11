#pragma once

#include "bricks/tet/journal.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/sha256.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Persistent store of games, setups and sessions.
 *
 * Games are a cache: the least recently used one is dropped when space runs out. Of setups and sessions, what nothing
 * needs is dropped then (`needed`). Objects are appended to one of two partitions; when it is full, the live ones are
 * copied to the other, which takes over once its commit record is written.
 */
class Library {
  public:
    static constexpr std::size_t max_object_size = 64 * 1024;

    /**
     * @brief A stored object.
     */
    struct Item {
        std::uint64_t id;
        ObjectKind kind;
        std::size_t size;
        std::vector<std::size_t> records; ///< Journal indices of its parts, in order.
    };

    std::uint64_t _version = 0; ///< Increases with every change of the contents.

    /// Not the root's: a full library drops played sessions too, but the last `last_played`.
    bool _drops_played = false;
    static constexpr std::size_t last_played = 3;

    Library(chronicler::PartitionHandle first, chronicler::PartitionHandle second) : m_halves{first, second} {
        std::optional<std::uint64_t> epoch;

        for (std::size_t i = 0; i < m_halves.size(); ++i) {
            const auto found = committed_epoch(m_halves[i]);

            if (found && (!epoch || *found > *epoch)) {
                epoch = found;
                m_active = i;
            }
        }

        if (!epoch) {
            begin_half(0, 1);
            m_journal->append({commit_record});
            update_free();
            return;
        }

        m_epoch = *epoch;
        open_half(m_active);
        rebuild_index();
    }

    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    const std::vector<Item>& items() const {
        return m_items;
    }

    bool contains(std::uint64_t id) const {
        return find(id) != nullptr;
    }

    const Item* find(std::uint64_t id) const {
        const auto it = std::find_if(m_items.begin(), m_items.end(), [&](const Item& i) { return i.id == id; });
        return it == m_items.end() ? nullptr : &*it;
    }

    /**
     * @brief Read a whole object.
     * @throws std::runtime_error If it is not stored.
     */
    std::vector<std::uint8_t> read(std::uint64_t id) const {
        return read(id, 0, max_object_size);
    }

    /**
     * @brief Read part of an object. Shorter at its end.
     * @throws std::runtime_error If it is not stored.
     */
    std::vector<std::uint8_t> read(std::uint64_t id, std::size_t offset, std::size_t size) const {
        return read_as<std::vector<std::uint8_t>>(id, offset, size);
    }

    /**
     * @brief Read part of an object as text, such as package code. Shorter at its end.
     * @throws std::runtime_error If it is not stored.
     */
    std::string read_text(std::uint64_t id, std::size_t offset, std::size_t size) const {
        return read_as<std::string>(id, offset, size);
    }

    /**
     * @brief Ranged access to a stored package, for decoding its index without reading its code.
     * @throws std::runtime_error If it is not stored. The source must not outlive the library.
     */
    PackageSource package_source(std::uint64_t id) const {
        const auto* item = find(id);

        if (!item)
            throw std::runtime_error("object is not in the library");

        return {.size = item->size,
                .read = [this, id](std::size_t offset, std::size_t size) { return read_text(id, offset, size); }};
    }

    /**
     * @brief Reads code ranges of a stored package, one at a time.
     */
    PackageCode package_code(std::uint64_t id) const {
        return [this, id](PackageIndex::Range range) { return read_text(id, range.offset, range.size); };
    }

    /**
     * @brief Objects that must not be dropped, such as the current game.
     */
    void pin(std::set<std::uint64_t> ids) {
        m_pinned = std::move(ids);
    }

    /**
     * @brief Note that a game is being used, or that a session's run was started.
     */
    void touch(std::uint64_t id) {
        const auto* item = find(id);

        if (!item || item->kind == ObjectKind::Setup || (!m_used.empty() && m_used.back() == id) ||
            (item->kind == ObjectKind::Session && started(id)))
            return;

        check_fault();
        const auto record = use_record(id);

        if (!m_journal->can_append(record.size()))
            compact(0);

        m_journal->append(record);
        mark_used(id);
        update_free();
    }

    /**
     * @brief Store an object. What nothing needs (`needed`) and games may be dropped to make space.
     * @return Its id.
     * @throws std::runtime_error If it is malformed or does not fit.
     */
    std::uint64_t put(std::span<const std::uint8_t> bytes) {
        if (bytes.size() > max_object_size)
            throw std::runtime_error("object too large");

        validate_object(bytes);
        const auto id = object_id(bytes);

        if (contains(id))
            return id;

        // The use record lets a new game count as recently used.
        const auto added = stored_size(bytes.size());

        check_fault();

        // Never more than compaction can rewrite, however well it is packed now.
        if (m_free < added || live_size() + added > live_capacity(m_items.size() + 1))
            compact(added);

        write(id, bytes);
        return id;
    }

    /**
     * @brief Id of the newest version of a game.
     */
    std::optional<std::uint64_t> newest_game(const std::string& name) const {
        return newest(name);
    }

    /**
     * @brief Id of the newest revision of setup `name` of game `game`; of two with one revision, the higher id.
     */
    std::optional<std::uint64_t> newest_setup(const std::string& name, const std::string& game) const {
        std::optional<std::pair<std::uint32_t, std::uint64_t>> best;

        each_setup([&](std::uint64_t id, const Setup& setup) {
            const std::pair candidate{setup.revision, id};

            if (setup.name == name && setup.game == game && (!best || candidate > *best))
                best = candidate;
        });

        return best ? std::optional(best->second) : std::nullopt;
    }

    /// Every stored setup, but one this firmware does not read.
    template <class Visit> void each_setup(Visit visit) const {
        for (const auto& item : m_items) {
            if (item.kind != ObjectKind::Setup)
                continue;

            std::optional<Setup> setup;

            try {
                setup = decode_setup(read(item.id));
            } catch (const std::runtime_error&) {
                continue;
            }

            visit(item.id, *setup);
        }
    }

  private:
    static constexpr std::uint8_t epoch_record = 'E';
    static constexpr std::uint8_t commit_record = 'C';
    static constexpr std::uint8_t part_record = 'P';
    static constexpr std::uint8_t used_record = 'U';
    static constexpr std::size_t s_part_size = 1000;
    static constexpr std::size_t s_part_header = 1 + 8 + 4 + 4;

    std::array<chronicler::PartitionHandle, 2> m_halves;
    std::size_t m_active = 0;
    std::uint64_t m_epoch = 0;
    std::unique_ptr<chronicler::Chronicler> m_log;
    std::unique_ptr<Journal> m_journal;
    std::vector<Item> m_items;
    std::vector<std::uint64_t> m_used; ///< Games and the sessions that were started, least recently used first.
    std::set<std::uint64_t> m_pinned;
    std::size_t m_free = 0; ///< Bytes certain to fit.
    bool m_faulted = false; ///< A compaction failed; the old half takes over at the next boot.

    void check_fault() const {
        if (m_faulted)
            throw std::runtime_error("library requires a restart after a storage failure");
    }

    void update_free() {
        m_free = m_journal->free_bytes(s_part_size + s_part_header);
    }

    std::size_t live_size() const {
        std::size_t out = 0;

        for (const auto& item : m_items)
            out += stored_size(item.size);

        return out;
    }

    /// What fits after a compaction, beside the small records.
    std::size_t live_capacity(std::size_t item_count) const {
        const auto reserve = 64 + item_count * 16;
        const auto total = Journal::capacity(m_halves[1 - m_active], s_part_size + s_part_header);
        return total > reserve ? total - reserve : 0;
    }

    /// The epoch of a half that was completed, or nothing if it is empty or was abandoned.
    static std::optional<std::uint64_t> committed_epoch(chronicler::PartitionHandle half) {
        auto log = chronicler::Chronicler::load(half, 1, false);

        if (!log)
            return std::nullopt;

        const Journal journal(*log, half);
        std::optional<std::uint64_t> epoch;

        for (std::size_t i = 0; i < journal.size(); ++i) {
            const auto record = journal.at(i);

            if (i == 0 && (record.size() != 9 || record[0] != epoch_record))
                return std::nullopt;

            if (i == 0)
                epoch = detail::Reader{.bytes = record, .offset = 1}.get(8);

            if (record[0] == commit_record)
                return epoch;
        }

        return std::nullopt;
    }

    void open_half(std::size_t half) {
        m_journal.reset();
        m_log.reset();
        m_log =
            std::make_unique<chronicler::Chronicler>(chronicler::Chronicler::load_or_create(m_halves[half], 1, false));
        m_journal = std::make_unique<Journal>(*m_log, m_halves[half]);
        update_free();
    }

    /// Start writing a half from scratch. It is not valid before its commit record.
    void begin_half(std::size_t half, std::uint64_t epoch) {
        m_journal.reset();
        m_log.reset();
        m_log = std::make_unique<chronicler::Chronicler>(chronicler::Chronicler::create(m_halves[half], 1, false));
        m_journal = std::make_unique<Journal>(*m_log, m_halves[half]);
        m_active = half;
        m_epoch = epoch;

        std::vector<std::uint8_t> record{epoch_record};
        detail::put(record, epoch, 8);
        m_journal->append(record);
        update_free();
    }

    void rebuild_index() {
        struct Partial {
            std::uint64_t id;
            std::size_t size;
            std::size_t received = 0;
            std::vector<std::size_t> records;
        };
        std::optional<Partial> partial;

        for (std::size_t i = 0; i < m_journal->size(); ++i) {
            const auto record = m_journal->at(i);
            detail::Reader in{.bytes = record};
            const auto type = in.get(1);

            if (type == used_record)
                mark_used(in.get(8));

            if (type != part_record)
                continue;

            const auto id = in.get(8);
            const auto size = in.get(4);
            const auto offset = in.get(4);

            // A write interrupted by a restart leaves an incomplete object, which is ignored.
            if (offset == 0)
                partial = Partial{.id = id, .size = static_cast<std::size_t>(size), .received = 0, .records = {}};

            if (!partial || partial->id != id || offset != partial->received)
                continue;

            partial->received += in.remaining();
            partial->records.push_back(i);

            if (partial->received == partial->size) {
                const auto first = m_journal->at(partial->records.front());
                add(id, object_kind(std::span(first).subspan(s_part_header)), partial->size,
                    std::move(partial->records));
                partial.reset();
            }
        }
    }

    void add(std::uint64_t id, ObjectKind kind, std::size_t size, std::vector<std::size_t> records) {
        if (!contains(id))
            m_items.push_back({.id = id, .kind = kind, .size = size, .records = std::move(records)});

        if (kind == ObjectKind::Game)
            mark_used(id);

        ++_version;
    }

    void mark_used(std::uint64_t id) {
        std::erase(m_used, id);
        m_used.push_back(id);
    }

    static std::vector<std::uint8_t> use_record(std::uint64_t id) {
        std::vector<std::uint8_t> record{used_record};
        detail::put(record, id, 8);
        return record;
    }

    static std::size_t stored_size(std::size_t size) {
        const auto parts = (size + s_part_size - 1) / s_part_size;
        return size + parts * (s_part_header + chronicler::detail::Geometry::record_overhead);
    }

    void write(std::uint64_t id, std::span<const std::uint8_t> bytes) {
        std::vector<std::size_t> records;

        for (std::size_t offset = 0; offset < bytes.size(); offset += s_part_size) {
            const auto part = bytes.subspan(offset, std::min(s_part_size, bytes.size() - offset));
            std::vector<std::uint8_t> record{part_record};
            detail::put(record, id, 8);
            detail::put(record, bytes.size(), 4);
            detail::put(record, offset, 4);
            record.insert(record.end(), part.begin(), part.end());

            m_journal->append(record);
            records.push_back(m_journal->size() - 1);
        }

        add(id, object_kind(bytes), bytes.size(), std::move(records));
        update_free();
    }

    bool started(std::uint64_t session) const {
        return std::find(m_used.begin(), m_used.end(), session) != m_used.end();
    }

    /// The sessions and setups that something needs: what is pinned; the sessions that were started, or of those only the
    /// last `last_played`; the setups of all these; and the newest revision of every setup. Not one that this firmware
    /// does not read, unless it is pinned.
    std::set<std::uint64_t> needed() const {
        std::set<std::uint64_t> out = m_pinned;
        std::size_t played = 0;

        for (auto id = m_used.rbegin(); id != m_used.rend(); ++id) {
            const auto* item = find(*id);

            if (item && item->kind == ObjectKind::Session && (!_drops_played || played++ < last_played))
                out.insert(*id);
        }

        for (const auto id : std::vector(out.begin(), out.end())) {
            const auto* item = find(id);

            if (!item || item->kind != ObjectKind::Session)
                continue;

            try {
                out.insert(decode_session(read(id)).setup);
            } catch (const std::runtime_error&) {
                if (!m_pinned.contains(id))
                    out.erase(id);
            }
        }

        std::map<std::pair<std::string, std::string>, std::pair<std::uint32_t, std::uint64_t>> newest;

        each_setup([&](std::uint64_t id, const Setup& setup) {
            auto& best = newest[{setup.name, setup.game}];
            best = std::max(best, {setup.revision, id});
        });

        for (const auto& [name, setup] : newest)
            out.insert(setup.second);

        return out;
    }

    /// Choose what to keep so that `added` more bytes fit, dropping what nothing needs, then games by last use.
    /// @throws std::runtime_error If that is impossible. Nothing is changed then.
    std::vector<Item> choose_kept(std::size_t added, std::size_t capacity) const {
        const auto needs = needed();
        auto kept = m_items;
        auto total = live_size() + added;

        std::erase_if(kept, [&](const Item& item) {
            if (item.kind == ObjectKind::Game || needs.contains(item.id))
                return false;

            total -= stored_size(item.size);
            return true;
        });

        for (const auto id : m_used) {
            if (total <= capacity)
                break;

            const auto it = std::find_if(kept.begin(), kept.end(), [&](const Item& i) { return i.id == id; });

            if (it == kept.end() || it->kind != ObjectKind::Game || m_pinned.contains(id))
                continue;

            total -= stored_size(it->size);
            kept.erase(it);
        }

        if (total > capacity)
            throw std::runtime_error(_drops_played ? "library is full"
                                                   : "library is full: the root keeps every game it has played, so it "
                                                     "holds no more until it is wiped");

        return kept;
    }

    /// Copy what is kept to the other half. The old half stays valid until the commit record.
    void compact(std::size_t added) {
        const auto kept = choose_kept(added, live_capacity(m_items.size() + (added == 0 ? 0 : 1)));
        m_faulted = true;

        // Declared in this order, so that the journal is destroyed before its log.
        const auto old_log = std::move(m_log);
        const auto old_journal = std::move(m_journal);
        const auto old_used = std::move(m_used);

        m_items.clear();
        m_used.clear();
        begin_half(1 - m_active, m_epoch + 1);

        for (const auto& item : kept) {
            std::vector<std::uint8_t> bytes;

            for (const auto index : item.records) {
                const auto record = old_journal->at(index);
                bytes.insert(bytes.end(), record.begin() + s_part_header, record.end());
            }

            write(item.id, bytes);
        }

        for (const auto id : old_used) {
            if (!contains(id))
                continue;

            m_journal->append(use_record(id));
            mark_used(id);
        }

        m_journal->append({commit_record});
        m_faulted = false;
        update_free();
        ++_version;
    }

    template <typename Container> Container read_as(std::uint64_t id, std::size_t offset, std::size_t size) const {
        const auto* item = find(id);

        if (!item)
            throw std::runtime_error("object is not in the library");

        Container out;
        const auto end = std::min(item->size, offset + size);

        if (end > offset)
            out.reserve(end - offset);

        for (std::size_t part = offset / s_part_size; offset < end; ++part) {
            const auto record = m_journal->at(item->records[part]);
            const auto begin = offset - part * s_part_size;
            const auto count = std::min(end - offset, s_part_size - begin);

            out.insert(out.end(), record.begin() + s_part_header + begin,
                       record.begin() + s_part_header + begin + count);
            offset += count;
        }

        return out;
    }

    /// A game begins with kind, str16 name and u32 revision; only that prefix is read.
    std::optional<std::uint64_t> newest(const std::string& name) const {
        std::optional<std::pair<std::uint32_t, std::uint64_t>> best;

        for (const auto& item : m_items) {
            if (item.kind != ObjectKind::Game)
                continue;

            const auto head = read(item.id, 0, 3);
            // A two-byte length always fits size_t.
            const auto length = static_cast<std::size_t>(detail::Reader{.bytes = head, .offset = 1}.get(2));
            const auto rest = read(item.id, 3, length + 4);
            detail::Reader in{.bytes = rest, .offset = length};
            const std::pair candidate{static_cast<std::uint32_t>(in.get(4)), item.id};
            const auto same = name.size() == length && std::equal(name.begin(), name.end(), rest.begin());

            if (same && (!best || candidate > *best))
                best = candidate;
        }

        return best ? std::optional(best->second) : std::nullopt;
    }
};

} // namespace bricks::tet
