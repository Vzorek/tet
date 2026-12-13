#pragma once

#include "bricks/tet/file_store.hpp"
#include "bricks/tet/objects.hpp"
#include "bricks/tet/sha256.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bricks::tet {

/**
 * @brief Persistent store of games, setups and the root's notes, one file each (docs/storage.md#the-library).
 *
 * Games are a cache: the least recently used one that is not pinned is dropped when space runs out. Setups and notes
 * are kept. A setup or notes put under a number that holds others replace them. An object is written to a temporary
 * file and renamed into place, so a power cut leaves the old one or the new one whole. The order in which the games
 * were used is kept in the file `lru`.
 */
class Library {
  public:
    static constexpr std::size_t max_object_size = 64 * 1024;

    /// Blocks kept free beyond what an object takes: room for LittleFS to split its metadata, and for the use order.
    static constexpr std::size_t reserve_blocks = 3;

    /**
     * @brief A stored object.
     */
    struct Item {
        std::uint64_t id;
        ObjectKind kind;
        std::size_t size;
    };

    std::uint64_t _version = 0; ///< Increases with every change of the contents.

    /// Reads what `store` holds. It must outlive the library.
    explicit Library(FileStore& store) : m_store(store) {
        load();
    }

    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;

    const std::vector<Item>& items() const {
        return m_items;
    }

    bool contains(std::uint64_t id) const {
        return find(id) != nullptr;
    }

    /// The hash of a stored object's bytes (`object_id`), which names a setup's content beside its number.
    /// @throws std::runtime_error If it is not stored.
    std::uint64_t content_hash(std::uint64_t id) const {
        if (const auto known = m_hashes.find(id); known != m_hashes.end())
            return known->second;

        return m_hashes[id] = object_id(read(id));
    }

    /// Whether the object `id` is stored with these contents.
    bool contains(std::uint64_t id, std::uint64_t hash) const {
        return contains(id) && content_hash(id) == hash;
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

    /// Pins one more, until the next `pin`.
    void keep(std::uint64_t id) {
        m_pinned.insert(id);
    }

    /**
     * @brief Note that a game is being used. The order is saved as far as it can be: a library too full to save it
     * keeps it until the next restart.
     */
    void touch(std::uint64_t id) {
        const auto* item = find(id);

        if (!item || item->kind != ObjectKind::Game || (!m_used.empty() && m_used.back() == id))
            return;

        mark_used(id);
        save_use();
    }

    /**
     * @brief Store an object, in place of a setup or notes of its number. Games that are not pinned may be dropped to
     * make space, least recently used first.
     * @return Its id (`stored_id`).
     * @throws std::runtime_error If it is malformed or does not fit. Nothing is dropped then, unless the files took
     * more space than counted.
     */
    std::uint64_t put(std::span<const std::uint8_t> bytes) {
        if (bytes.size() > max_object_size)
            throw std::runtime_error("object too large");

        validate_object(bytes);
        const auto id = stored_id(bytes);
        const auto kind = object_kind(bytes);

        if (const auto* item = find(id); item && (item->kind == ObjectKind::Game || std::ranges::equal(read(id), bytes)))
            return id;

        make_room(cost(bytes.size()));
        const auto name = file_name(id, kind);
        const auto partial = name + std::string(temporary);

        try {
            m_store.write(partial, bytes);
            m_store.rename(partial, name);
        } catch (...) {
            // The store may be part way through; what it holds is the truth.
            try {
                m_store.remove(partial);
                load();
            } catch (...) {
            }

            throw;
        }

        add({.id = id, .kind = kind, .size = bytes.size()});

        // A new game counts as used.
        if (kind == ObjectKind::Game)
            save_use();

        return id;
    }

    /**
     * @brief Id of the newest version of a game.
     */
    std::optional<std::uint64_t> newest_game(const std::string& name) const {
        return newest(name);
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
    static constexpr std::string_view temporary = ".new";
    static constexpr std::string_view use_file = "lru";

    FileStore& m_store;
    std::vector<Item> m_items;
    std::vector<std::uint64_t> m_used; ///< Games, least recently used first.
    std::set<std::uint64_t> m_pinned;
    mutable std::map<std::uint64_t, std::uint64_t> m_hashes; ///< `content_hash` of objects read since they were stored.

    /// `g-<the id in 16 hex digits>`, `s-<number>`, `n-<number>`.
    static std::string file_name(std::uint64_t id, ObjectKind kind) {
        if (kind == ObjectKind::Game)
            return "g-" + detail::hex_number(id, 16);

        return std::string(kind == ObjectKind::Setup ? "s-" : "n-") + std::to_string(id & 0xffff);
    }

    /// The object a file holds, or nothing for another file.
    static std::optional<Item> parse_name(const FileStore::Entry& entry) {
        const std::string_view name = entry.name;

        if (name.size() < 3 || name[1] != '-' || (name[0] != 'g' && name[0] != 's' && name[0] != 'n'))
            return std::nullopt;

        const auto digits = name.substr(2);
        const bool game = name[0] == 'g';
        std::uint64_t value = 0;
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value, game ? 16 : 10);

        if (error != std::errc{} || end != digits.data() + digits.size() || (!game && (value == 0 || value > 0xffff)))
            return std::nullopt;

        const auto number = static_cast<std::uint16_t>(value);
        const Item item{.id = game ? value : name[0] == 's' ? setup_id(number) : notes_id(number),
                        .kind = game ? ObjectKind::Game : name[0] == 's' ? ObjectKind::Setup : ObjectKind::Notes,
                        .size = entry.size};

        // Only the one spelling the library writes.
        if (name != file_name(item.id, item.kind))
            return std::nullopt;

        return item;
    }

    /// Index the files, and remove what a power cut left half written. Games the use order lacks count as the oldest.
    void load() {
        m_items.clear();
        m_hashes.clear();
        m_used.clear();
        ++_version;

        for (const auto& entry : m_store.list()) {
            if (entry.name.ends_with(temporary)) {
                m_store.remove(entry.name);
                continue;
            }

            if (const auto item = parse_name(entry); item && item->size > 0 && item->size <= max_object_size)
                m_items.push_back(*item);
        }

        std::ranges::sort(m_items, {}, &Item::id);

        for (const auto& item : m_items) {
            if (item.kind == ObjectKind::Game)
                m_used.push_back(item.id);
        }

        for (const auto id : saved_use()) {
            if (std::ranges::find(m_used, id) != m_used.end())
                mark_used(id);
        }
    }

    /// The use order as saved: ids of 8 bytes, least recently used first.
    std::vector<std::uint64_t> saved_use() const {
        std::vector<std::uint8_t> bytes(8 * 512);
        std::vector<std::uint64_t> out;

        try {
            bytes.resize(m_store.read(std::string(use_file), 0, bytes));
        } catch (const std::runtime_error&) {
            return out;
        }

        for (std::size_t at = 0; at + 8 <= bytes.size(); at += 8)
            out.push_back(detail::Reader{.bytes = bytes, .offset = at}.get(8));

        return out;
    }

    void save_use() {
        std::vector<std::uint8_t> bytes;

        for (const auto id : m_used)
            detail::put(bytes, id, 8);

        const auto name = std::string(use_file);
        const auto partial = name + std::string(temporary);

        try {
            m_store.write(partial, bytes);
            m_store.rename(partial, name);
        } catch (const std::runtime_error&) {
        }
    }

    void add(Item item) {
        const auto it = std::ranges::find(m_items, item.id, &Item::id);
        m_hashes.erase(item.id);

        if (it == m_items.end())
            m_items.push_back(item);
        else
            *it = item;

        if (item.kind == ObjectKind::Game)
            mark_used(item.id);

        ++_version;
    }

    void drop(std::uint64_t id) {
        const auto it = std::ranges::find(m_items, id, &Item::id);
        m_store.remove(file_name(id, it->kind));
        m_items.erase(it);
        m_hashes.erase(id);
        std::erase(m_used, id);
        ++_version;
    }

    void mark_used(std::uint64_t id) {
        std::erase(m_used, id);
        m_used.push_back(id);
    }

    /// Bytes an object of `size` takes: whole blocks, less the skip-list pointers each holds (`BlockModel`).
    std::size_t cost(std::size_t size) const {
        return BlockModel{.capacity = 0, .block = m_store.block_size()}.blocks(size) * m_store.block_size();
    }

    std::size_t needed(std::size_t bytes) const {
        return bytes + reserve_blocks * m_store.block_size();
    }

    /// Drop games that are not pinned, least recently used first, until `bytes` fit beside the reserve.
    /// @throws std::runtime_error If, by the blocks they take, they would not; nothing is dropped then.
    void make_room(std::size_t bytes) {
        auto free = m_store.free_bytes();

        if (free >= needed(bytes))
            return;

        std::vector<std::uint64_t> victims;

        for (const auto id : m_used) {
            if (free >= needed(bytes))
                break;

            if (m_pinned.contains(id))
                continue;

            victims.push_back(id);
            free += cost(find(id)->size);
        }

        if (free < needed(bytes))
            throw std::runtime_error("library is full");

        for (const auto id : victims) {
            drop(id);

            if (m_store.free_bytes() >= needed(bytes))
                break;
        }

        save_use();

        if (m_store.free_bytes() < needed(bytes))
            throw std::runtime_error("library is full");
    }

    template <typename Container> Container read_as(std::uint64_t id, std::size_t offset, std::size_t size) const {
        const auto* item = find(id);

        if (!item)
            throw std::runtime_error("object is not in the library");

        Container out;
        const auto end = std::min(item->size, offset + size);

        if (end <= offset)
            return out;

        out.resize(end - offset);
        const auto bytes = std::span(reinterpret_cast<std::uint8_t*>(out.data()), out.size());

        if (m_store.read(file_name(id, item->kind), offset, bytes) != out.size())
            throw std::runtime_error("object is cut short in the library");

        return out;
    }

    /// A game begins with kind, str16 name and u32 revision; only that prefix is read.
    std::optional<std::uint64_t> newest(const std::string& name) const {
        std::optional<std::pair<std::uint32_t, std::uint64_t>> best;

        for (const auto& item : m_items) {
            if (item.kind != ObjectKind::Game)
                continue;

            // 'G', the format version, then the name's length; a two-byte length always fits size_t.
            const auto head = read(item.id, 0, 5);
            const auto length = static_cast<std::size_t>(detail::Reader{.bytes = head, .offset = 3}.get(2));
            const auto rest = read(item.id, 5, length + 4);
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
