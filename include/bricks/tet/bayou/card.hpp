#pragma once

#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/package.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

namespace bricks::tet::bayou {

/**
 * @brief Page access to the one card selected for a visit: MIFARE Ultralight or NTAG21x, four-byte pages.
 *
 * The firmware implements it over the MFRC522 driver; tests use a fake. A failed call may still have reached the card.
 */
class CardSession {
  public:
    using Page = std::array<std::uint8_t, 4>;

    virtual ~CardSession() = default;

    /// The UID as selected: 4, 7 or 10 bytes.
    virtual std::span<const std::uint8_t> uid() const = 0;

    /// Pages the card has, from its version; 0 for a card type the reader does not support.
    virtual std::size_t page_count() const = 0;

    virtual bool read(std::size_t page, Page& out) = 0;

    /// One four-byte page (Ultralight WRITE). Pages are verified by reading them back.
    virtual bool write(std::size_t page, const Page& in) = 0;
};

/**
 * @brief A guest class's data on one card: the header, the newer valid state slot and its pending ring entries.
 *
 * See tet/docs/guests.md#card-layout.
 */
struct CardImage {
    /// Words of a slot's state: the class's state bytes four a page, then the monotonic fields.
    static constexpr std::size_t max_state_words = device_limits::state_bytes / 4 + device_limits::targets;

    struct Header {
        std::uint32_t class_id = 0;
        std::uint32_t run = 0;
        std::uint32_t card = 0;
        std::uint32_t uid_hash = 0;
    };

    /// One committed state: the newer of the two slots.
    struct Slot {
        std::uint32_t revision = 0; ///< Grows by one with every commit; the newer valid slot wins.
        std::uint32_t events = 0;   ///< Number of the last event the card committed.
        std::uint32_t pending = 0;  ///< Bit p: ring entry p holds an event the root has not confirmed to a host.
        std::array<std::uint8_t, device_limits::state_bytes> state{}; ///< The class's state bytes.
        std::array<std::uint32_t, device_limits::targets> targets{};  ///< Its monotonic fields.

        bool operator==(const Slot&) const = default;
    };

    struct Entry {
        std::uint32_t number = 0; ///< Card event number.
        std::uint32_t host = 0;   ///< Owner id of the host that executed it.
        std::array<std::uint32_t, device_limits::card_payload_words> payload{};

        bool operator==(const Entry&) const = default;
    };

    Header header;
    Slot slot;
    std::size_t active = 0;                             ///< Which slot holds `slot`.
    std::array<Entry, device_limits::card_ring> ring{}; ///< Valid where `slot.pending` has its bit.
};

/**
 * @brief Reads and commits one guest class's data on one card, following the layout in its package.
 *
 * Every word is little endian in one page. A commit writes the ring entry, if any, then the inactive slot, its checksum
 * page last: that page is the commit point. Every page is read back. See tet/docs/guests.md#a-visit.
 */
class CardStore {
  public:
    enum class Status {
        Ok,
        Unsupported, ///< The reader does not know the card type.
        Undersized,  ///< The card has fewer pages than the layout.
        Locked,      ///< Lock bits protect pages the layout uses, or a write was refused.
        Unreadable,  ///< A read failed: the card left or the field is weak.
        Blank,       ///< No Tet header: the card was never provisioned.
        WrongLayout, ///< Another class or another layout of this class.
        WrongRun,    ///< Provisioned for another run.
        WrongCard,   ///< The header belongs to a card with another UID.
        NoState,     ///< No valid slot: the card must not be reinitialized silently.
        Conflict,    ///< Both slots claim one revision with different contents.
        Corrupt,     ///< A pending ring entry fails its checksum.
        Provisioned, ///< Provisioning refused: the card already belongs to this run.
    };

    /// Outcome of a write sequence.
    enum class Commit {
        Committed,    ///< The commit page was written and read back.
        NotCommitted, ///< Failed before the commit page: the previous state stands.
        Ambiguous,    ///< Failed on the commit page: the next visit reads which state stands.
    };

    static constexpr std::uint32_t magic = 0x6354'4554; ///< "TETc".
    static constexpr unsigned attempts = 4;

    CardStore(CardSession& card, const PackageIndex::Guest& layout, std::uint32_t class_id, std::uint32_t run)
        : m_card(card), m_layout(layout), m_class_id(class_id), m_run(run) {}

    /// Class code in the card's header, before the class is known; 0 if there is no readable Tet header.
    static std::uint32_t header_class(CardSession& card) {
        std::uint32_t words[2];

        for (std::size_t i = 0; i < 2; ++i) {
            if (!read_word(card, device_limits::card_first_page + i, words[i]))
                return 0;
        }

        return words[0] == magic ? (words[1] & 0xff) : 0;
    }

    static std::uint32_t uid_hash(std::span<const std::uint8_t> uid) {
        std::uint32_t hash = 0x811c'9dc5;

        for (const auto byte : uid)
            hash = (hash ^ byte) * 0x0100'0193;

        return hash;
    }

    /// Packed layout identity in the header: class code, ring entries, state words and entry words.
    std::uint32_t layout_word() const {
        return m_class_id | std::uint32_t{m_layout.ring} << 8 | std::uint32_t(state_words()) << 16 |
               std::uint32_t{m_layout.entry_words} << 24;
    }

    /// Read and validate everything a visit needs.
    Status load(CardImage& image) {
        if (const auto status = check_card(); status != Status::Ok)
            return status;

        if (const auto status = read_header(image.header); status != Status::Ok)
            return status;

        std::array<CardImage::Slot, 2> slots{};
        std::array<bool, 2> valid{};

        for (std::size_t i = 0; i < 2; ++i) {
            const auto status = read_slot(i, image.header, slots[i], valid[i]);

            if (status != Status::Ok)
                return status;
        }

        if (!valid[0] && !valid[1])
            return Status::NoState;

        if (valid[0] && valid[1] && slots[0].revision == slots[1].revision && !(slots[0] == slots[1]))
            return Status::Conflict;

        image.active = valid[0] && (!valid[1] || slots[0].revision >= slots[1].revision) ? 0 : 1;
        image.slot = slots[image.active];

        for (std::size_t p = 0; p < m_layout.ring; ++p) {
            if (!((image.slot.pending >> p) & 1))
                continue;

            const auto status = read_entry(p, image.header, image.ring[p]);

            if (status != Status::Ok)
                return status;

            if (image.ring[p].number == 0 || image.ring[p].number > image.slot.events)
                return Status::Corrupt;
        }

        return Status::Ok;
    }

    /**
     * Write a fresh card: invalidate both slots, write the header, then the first slot with `state` and `targets`.
     * Refuses a card that already holds a header of this run: reinitializing could resurrect consumed state.
     */
    Status provision(std::uint32_t card_id, const CardImage::Slot& state, Commit& result) {
        result = Commit::NotCommitted;

        if (const auto status = check_card(); status != Status::Ok)
            return status;

        CardImage::Header existing;
        const auto current = read_header(existing);

        if (current == Status::Unreadable)
            return current;

        if (current != Status::Blank && existing.run == m_run)
            return Status::Provisioned;

        const CardImage::Header header{
            .class_id = m_class_id, .run = m_run, .card = card_id, .uid_hash = uid_hash(m_card.uid())};
        const std::uint32_t words[] = {magic, layout_word(), header.run, header.card, header.uid_hash, 0};

        for (std::size_t i = 0; i < 2; ++i) {
            if (!write_word(slot_page(i) + m_layout.slot_words() - 1, 0))
                return Status::Locked;
        }

        for (std::size_t i = 0; i < std::size(words); ++i) {
            if (!write_word(header_page() + i, words[i]))
                return Status::Locked;
        }

        if (!write_word(header_page() + std::size(words), plain_checksum(words)))
            return Status::Locked;

        auto slot = state;
        slot.revision = 1;
        slot.events = slot.pending = 0;
        result = write_slot(0, header, slot);
        return Status::Ok;
    }

    /**
     * Commit `next` as the newer slot. `entry`, when given, goes to ring position `position` first, which must not be
     * pending in the active slot, so that no committed entry is ever overwritten.
     */
    Commit commit(const CardImage& image, const CardImage::Slot& next, const CardImage::Entry* entry = nullptr,
                  std::size_t position = 0) {
        if (entry) {
            if (position >= m_layout.ring || ((image.slot.pending >> position) & 1))
                return Commit::NotCommitted;

            std::array<std::uint32_t, device_limits::card_payload_words + 2> words{entry->number, entry->host};
            std::copy_n(entry->payload.begin(), m_layout.entry_words, words.begin() + 2);
            const auto content = std::span(words).first(m_layout.entry_words + 2);
            const auto page = entry_page(position);

            for (std::size_t i = 0; i < content.size(); ++i) {
                if (!write_word(page + i, content[i]))
                    return Commit::NotCommitted;
            }

            if (!write_word(page + content.size(), checksum(image.header, content)))
                return Commit::NotCommitted;
        }

        return write_slot(1 - image.active, image.header, next);
    }

  private:
    CardSession& m_card;
    PackageIndex::Guest m_layout;
    std::uint32_t m_class_id;
    std::uint32_t m_run;

    std::size_t header_page() const {
        return m_layout.first_page;
    }

    std::size_t slot_page(std::size_t slot) const {
        return header_page() + PackageIndex::Guest::header_words + slot * m_layout.slot_words();
    }

    std::size_t entry_page(std::size_t position) const {
        return slot_page(2) + position * m_layout.entry_size();
    }

    std::size_t state_words() const {
        return std::size_t{m_layout.state_pages} + m_layout.targets;
    }

    Status check_card() {
        const auto pages = m_card.page_count();

        if (pages == 0)
            return Status::Unsupported;

        if (pages < header_page() + m_layout.used_pages())
            return Status::Undersized;

        // Static lock bits (page 2, bytes 2 and 3) cover pages 3 to 15; any set over our pages refuses the card.
        CardSession::Page locks{};

        if (!read_page(m_card, 2, locks))
            return Status::Unreadable;

        const std::uint16_t bits = static_cast<std::uint16_t>(locks[2] | locks[3] << 8);

        for (std::size_t page = header_page(); page < 16 && page < header_page() + m_layout.used_pages(); ++page) {
            if ((bits >> page) & 1)
                return Status::Locked;
        }

        return Status::Ok;
    }

    Status read_header(CardImage::Header& header) {
        std::array<std::uint32_t, PackageIndex::Guest::header_words> words{};

        if (!read_words(header_page(), words))
            return Status::Unreadable;

        if (words[0] != magic || plain_checksum(std::span(words).first(6)) != words[6])
            return Status::Blank;

        header = {.class_id = words[1] & 0xff, .run = words[2], .card = words[3], .uid_hash = words[4]};

        if (words[1] != layout_word() || words[5] != 0)
            return Status::WrongLayout;

        if (header.run != m_run)
            return Status::WrongRun;

        if (header.uid_hash != uid_hash(m_card.uid()))
            return Status::WrongCard;

        return Status::Ok;
    }

    Status read_slot(std::size_t index, const CardImage::Header& header, CardImage::Slot& slot, bool& valid) {
        std::array<std::uint32_t, CardImage::max_state_words + PackageIndex::Guest::slot_overhead> words{};
        const auto content = std::span(words).first(m_layout.slot_words());

        if (!read_words(slot_page(index), content))
            return Status::Unreadable;

        valid = checksum(header, content.first(content.size() - 1)) == content.back() && content[0] != 0;
        slot = {.revision = content[0], .events = content[1], .pending = content[2]};

        // The state bytes as the pages hold them, little endian; the monotonic fields a word each.
        for (std::size_t i = 0; i < m_layout.state_pages; ++i)
            store_value(slot.state, {.offset = static_cast<std::uint8_t>(4 * i), .width = 4}, content[3 + i]);

        std::copy_n(content.begin() + 3 + m_layout.state_pages, m_layout.targets, slot.targets.begin());

        if (valid && m_layout.ring < 32 && (slot.pending >> m_layout.ring))
            valid = false;

        return Status::Ok;
    }

    Status read_entry(std::size_t position, const CardImage::Header& header, CardImage::Entry& entry) {
        std::array<std::uint32_t, device_limits::card_payload_words + PackageIndex::Guest::entry_overhead> words{};
        const auto content = std::span(words).first(m_layout.entry_size());

        if (!read_words(entry_page(position), content))
            return Status::Unreadable;

        if (checksum(header, content.first(content.size() - 1)) != content.back())
            return Status::Corrupt;

        entry = {.number = content[0], .host = content[1]};
        std::copy_n(content.begin() + 2, m_layout.entry_words, entry.payload.begin());
        return Status::Ok;
    }

    /// Slot pages, then its checksum page: the commit point.
    Commit write_slot(std::size_t index, const CardImage::Header& header, const CardImage::Slot& slot) {
        std::array<std::uint32_t, CardImage::max_state_words + 3> words{slot.revision, slot.events, slot.pending};
        for (std::size_t i = 0; i < m_layout.state_pages; ++i)
            words[3 + i] = static_cast<std::uint32_t>(
                load_value(slot.state, {.offset = static_cast<std::uint8_t>(4 * i), .width = 4}));

        std::copy_n(slot.targets.begin(), m_layout.targets, words.begin() + 3 + m_layout.state_pages);
        const auto content = std::span(words).first(state_words() + 3);
        const auto page = slot_page(index);

        for (std::size_t i = 0; i < content.size(); ++i) {
            if (!write_word(page + i, content[i]))
                return Commit::NotCommitted;
        }

        return write_word(page + content.size(), checksum(header, content)) ? Commit::Committed : Commit::Ambiguous;
    }

    bool read_words(std::size_t page, std::span<std::uint32_t> out) {
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (!read_word(m_card, page + i, out[i]))
                return false;
        }

        return true;
    }

    static bool read_page(CardSession& card, std::size_t page, CardSession::Page& out) {
        for (unsigned attempt = 0; attempt < attempts; ++attempt) {
            if (card.read(page, out))
                return true;
        }

        return false;
    }

    static bool read_word(CardSession& card, std::size_t page, std::uint32_t& out) {
        CardSession::Page bytes{};

        if (!read_page(card, page, bytes))
            return false;

        out = bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<std::uint32_t>(bytes[3]) << 24;
        return true;
    }

    /// Write and read back, retrying as the routing game's card readers do.
    bool write_word(std::size_t page, std::uint32_t value) {
        const CardSession::Page bytes{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                      static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};

        for (unsigned attempt = 0; attempt < attempts; ++attempt) {
            CardSession::Page back{};

            if (m_card.write(page, bytes) && m_card.read(page, back) && back == bytes)
                return true;
        }

        return false;
    }

    /// CRC-32 (IEEE) over the binding words and `content`, little endian.
    static std::uint32_t plain_checksum(std::span<const std::uint32_t> content,
                                        std::initializer_list<std::uint32_t> binding = {}) {
        std::uint32_t crc = 0xffff'ffff;
        const auto add = [&](std::uint32_t word) {
            for (unsigned byte = 0; byte < 4; ++byte) {
                crc ^= (word >> (8 * byte)) & 0xff;

                for (unsigned bit = 0; bit < 8; ++bit)
                    crc = (crc >> 1) ^ (0xedb8'8320u & (0u - (crc & 1)));
            }
        };

        for (const auto word : binding)
            add(word);

        for (const auto word : content)
            add(word);

        return ~crc;
    }

    /// Slots and entries are bound to the run and card, so a stale slot of another run or card never validates.
    static std::uint32_t checksum(const CardImage::Header& header, std::span<const std::uint32_t> content) {
        return plain_checksum(content, {header.run, header.card});
    }
};

/// A status's name, as a renderer learns why a card was refused (`Guest::refused`); "Ok" for `Ok`.
constexpr std::string_view name(CardStore::Status status) {
    using Status = CardStore::Status;

    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::Unsupported:
        return "Unsupported";
    case Status::Undersized:
        return "Undersized";
    case Status::Locked:
        return "Locked";
    case Status::Unreadable:
        return "Unreadable";
    case Status::Blank:
        return "Blank";
    case Status::WrongLayout:
        return "WrongLayout";
    case Status::WrongRun:
        return "WrongRun";
    case Status::WrongCard:
        return "WrongCard";
    case Status::NoState:
        return "NoState";
    case Status::Conflict:
        return "Conflict";
    case Status::Corrupt:
        return "Corrupt";
    case Status::Provisioned:
        break;
    }

    return "Provisioned";
}

} // namespace bricks::tet::bayou
