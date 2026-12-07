#pragma once

#include "bricks/tet/bayou/codec.hpp"
#include "bricks/tet/bayou/limits.hpp"
#include "bricks/tet/bayou/types.hpp"
#include "bricks/tet/package.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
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
 * @brief A card's persistent page (page 4): physical properties an organizer gives it, kept across runs. See
 * tet/docs/guests.md#the-persistent-page.
 */
struct CardLabel {
    static constexpr std::size_t page = 4;
    static constexpr std::uint8_t marker = 0x50;

    std::uint8_t colour = 0;
    std::uint16_t marking = 0;

    bool operator==(const CardLabel&) const = default;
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
        std::uint32_t layout = 0; ///< Class code, ring entries, state words and entry bytes (`CardStore::layout_word`).
        std::uint32_t run = 0;
        DeviceId card = 0;

        std::uint32_t class_id() const {
            return layout & 0xff;
        }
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

    /// A ring entry: its event's code byte and recorded values at the guest class's widths, padded with zeros, as on
    /// the card. Only the guest class reads them.
    struct Entry {
        std::uint32_t number = 0; ///< Card event number, at most `CardStore::max_events`.
        std::array<std::uint8_t, device_limits::card_entry_bytes> bytes{};

        bool operator==(const Entry&) const = default;
    };

    Header header;
    Slot slot;
    std::size_t active = 0;                             ///< Which slot holds `slot`.
    std::array<Entry, device_limits::card_ring> ring{}; ///< Valid where `slot.pending` has its bit.
};

/**
 * @brief Reads, provisions and commits one guest class's data on one card, following its layout for the card's model.
 *
 * Every word is little endian in one page. A ring entry is a page of its u16 event number, the layout's `entry_bytes`
 * of its event (code byte and recorded values) in whole pages, and a checksum page. A commit writes the ring entry, if
 * any, then the inactive slot, its checksum page last: that page is the commit point. Every page is read back. See
 * tet/docs/guests.md#a-visit and #card-layout.
 */
class CardStore {
  public:
    /// A card's events in a run: a ring entry's number is a u16, so the host refuses an event past it.
    static constexpr std::uint32_t max_events = 0xffff;

    enum class Status {
        Ok,
        Unsupported, ///< Not an NXP NTAG213, 215 or 216.
        Undersized,  ///< The class has no layout for the card's model.
        Locked,      ///< Lock bits protect pages the layout uses, or a write was refused.
        Unreadable,  ///< A read failed: the card left or the field is weak.
        WrongLayout, ///< Another class or another layout of this class.
        WrongCard,   ///< The header belongs to a card with another UID.
        NoState,     ///< No valid slot under a whole header of this run; a damaged header counts as none.
        Conflict,    ///< Both slots claim one revision with different contents.
        Corrupt,     ///< A pending ring entry fails its checksum.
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
        : m_card(card), m_layout(layout), m_class_id(class_id), m_run(run) {
        if (const auto found = model(card))
            m_ring = layout.ring[*found];
    }

    /// The card's id, its UID's six serial bytes; none unless the UID is NXP's seven bytes.
    static std::optional<DeviceId> id(const CardSession& card) {
        const auto uid = card.uid();

        if (uid.size() != 7 || uid[0] != 0x04)
            return std::nullopt;

        DeviceId out = 0;

        for (const auto byte : uid.subspan(1))
            out = out << 8 | byte;

        return out;
    }

    /// The card's model, an index into `device_limits::card_model_pages`.
    static std::optional<std::size_t> model(const CardSession& card) {
        const auto& pages = device_limits::card_model_pages;
        const auto found = std::find(pages.begin(), pages.end(), card.page_count());
        return found == pages.end() ? std::nullopt : std::optional(std::size_t(found - pages.begin()));
    }

    /// A run's tag on cards: FNV-1a 32 over the session id, which names the root, and the run, little endian.
    static std::uint32_t run_tag(std::uint64_t session, std::uint64_t run) {
        std::uint32_t hash = 0x811c'9dc5;

        for (unsigned byte = 0; byte < 16; ++byte)
            hash = (hash ^ static_cast<std::uint8_t>((byte < 8 ? session : run) >> (8 * (byte % 8)))) * 0x0100'0193u;

        return hash;
    }

    /// Read the header into `out` if it is whole (magic and checksum), of whichever run; false if a read failed.
    static bool read_header(CardSession& card, std::optional<CardImage::Header>& out) {
        std::array<std::uint32_t, PackageIndex::Guest::header_words> words{};
        out.reset();

        for (std::size_t i = 0; i < words.size(); ++i) {
            if (!read_word(card, device_limits::card_first_page + i, words[i]))
                return false;
        }

        if (words[0] == magic && plain_checksum(std::span(words).first(5)) == words[5] && words[4] <= 0xffff)
            out = CardImage::Header{.layout = words[1], .run = words[2], .card = DeviceId{words[4]} << 32 | words[3]};

        return true;
    }

    /// Read the persistent page into `out` if it is labelled; false if the read failed.
    static bool read_label(CardSession& card, std::optional<CardLabel>& out) {
        std::uint32_t word = 0;
        out.reset();

        if (!read_word(card, CardLabel::page, word))
            return false;

        if ((word & 0xff) == CardLabel::marker)
            out = CardLabel{.colour = static_cast<std::uint8_t>(word >> 8), .marking = static_cast<std::uint16_t>(word >> 16)};

        return true;
    }

    /// Write the persistent page, unless it holds `label` already; run provisioning never does.
    static Status write_label(CardSession& card, const CardLabel& label) {
        if (!id(card) || !model(card))
            return Status::Unsupported;

        if (std::optional<CardLabel> current; read_label(card, current) && current == label)
            return Status::Ok;

        const auto word = CardLabel::marker | std::uint32_t{label.colour} << 8 | std::uint32_t{label.marking} << 16;
        return write_word(card, CardLabel::page, word) ? Status::Ok : Status::Locked;
    }

    /// Packed layout identity in the header: class code, ring entries, state words and entry payload bytes.
    std::uint32_t layout_word() const {
        return m_class_id | std::uint32_t(m_ring) << 8 | std::uint32_t(state_words()) << 16 |
               std::uint32_t{m_layout.entry_bytes} << 24;
    }

    /// Whether the class can use a card with an id and a model, before `load` or `provision`: dynamic lock bits (pages
    /// 40, 130, 226) are not checked.
    Status check() {
        if (!m_ring)
            return Status::Undersized;

        // Static lock bits (page 2, bytes 2 and 3) cover pages 3 to 15; any set over our pages refuses the card.
        CardSession::Page locks{};

        if (!read_page(m_card, 2, locks))
            return Status::Unreadable;

        const std::uint16_t bits = static_cast<std::uint16_t>(locks[2] | locks[3] << 8);
        const auto end = header_page() + m_layout.used_pages(m_ring);

        for (std::size_t page = header_page(); page < 16 && page < end; ++page) {
            if ((bits >> page) & 1)
                return Status::Locked;
        }

        return Status::Ok;
    }

    /// Read and validate everything a visit needs, under `header`, a header of this run.
    Status load(const CardImage::Header& header, CardImage& image) {
        if (header.layout != layout_word())
            return Status::WrongLayout;

        if (header.card != id(m_card))
            return Status::WrongCard;

        image.header = header;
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

        for (std::size_t p = 0; p < m_ring; ++p) {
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
     * Provision the card for this run with the initial `state` and `targets`: invalidate both slots, write slot A,
     * then the header, its checksum page last, the commit point. Until it lands the card holds no header of this run;
     * a write that fails leaves the card to be provisioned again.
     */
    Commit provision(const CardImage::Slot& state, CardImage::Header& header) {
        header = {.layout = layout_word(), .run = m_run, .card = *id(m_card)};
        const std::uint32_t words[] = {magic, header.layout, header.run, static_cast<std::uint32_t>(header.card),
                                       static_cast<std::uint32_t>(header.card >> 32)};

        for (std::size_t i = 0; i < 2; ++i) {
            if (!write_word(m_card, slot_page(i) + m_layout.slot_words() - 1, 0))
                return Commit::NotCommitted;
        }

        auto slot = state;
        slot.revision = 1;
        slot.events = slot.pending = 0;

        if (write_slot(0, header, slot) != Commit::Committed)
            return Commit::NotCommitted;

        for (std::size_t i = 0; i < std::size(words); ++i) {
            if (!write_word(m_card, header_page() + i, words[i]))
                return Commit::NotCommitted;
        }

        return write_word(m_card, header_page() + std::size(words), plain_checksum(words)) ? Commit::Committed
                                                                                           : Commit::Ambiguous;
    }

    /**
     * Commit `next` as the newer slot. `entry`, when given, goes to ring position `position` first, which must not be
     * pending in the active slot, so that no committed entry is ever overwritten; one whose number or bytes do not fit
     * the layout is not committed.
     */
    Commit commit(const CardImage& image, const CardImage::Slot& next, const CardImage::Entry* entry = nullptr,
                  std::size_t position = 0) {
        if (entry) {
            std::array<std::uint32_t, max_entry_pages> words{};

            if (position >= m_ring || ((image.slot.pending >> position) & 1) || !encode(*entry, words))
                return Commit::NotCommitted;

            const auto content = std::span(words).first(1 + m_layout.entry_pages());
            const auto page = entry_page(position);

            for (std::size_t i = 0; i < content.size(); ++i) {
                if (!write_word(m_card, page + i, content[i]))
                    return Commit::NotCommitted;
            }

            if (!write_word(m_card, page + content.size(), checksum(image.header, content)))
                return Commit::NotCommitted;
        }

        return write_slot(1 - image.active, image.header, next);
    }

    /// Ring entries on this card.
    std::size_t ring() const {
        return m_ring;
    }

  private:
    /// Pages of a ring entry before its checksum, at most.
    static constexpr std::size_t max_entry_pages = 1 + (device_limits::card_entry_bytes + 3) / 4;

    CardSession& m_card;
    PackageIndex::Guest m_layout;
    std::uint32_t m_class_id;
    std::uint32_t m_run;
    std::size_t m_ring = 0; ///< The layout's ring for the card's model; 0 for an unknown model or one it does not fit.

    /// An entry's pages: its number, then its bytes, padded with zeros.
    bool encode(const CardImage::Entry& entry, std::span<std::uint32_t, max_entry_pages> out) const {
        std::array<std::uint8_t, 4 * (max_entry_pages - 1)> bytes{};

        if (entry.number > max_events || entry.bytes[0] == 0 ||
            std::any_of(entry.bytes.begin() + m_layout.entry_bytes, entry.bytes.end(),
                        [](std::uint8_t byte) { return byte != 0; }))
            return false;

        std::ranges::copy(entry.bytes, bytes.begin());
        out[0] = entry.number;

        for (std::size_t i = 0; i < m_layout.entry_pages(); ++i)
            out[1 + i] = load_page(std::span(bytes).subspan(4 * i, 4));

        return true;
    }

    /// An entry from its pages before the checksum; false unless its bytes past the layout's are padding.
    bool decode(std::span<const std::uint32_t> pages, CardImage::Entry& entry) const {
        std::array<std::uint8_t, 4 * (max_entry_pages - 1)> bytes{};

        for (std::size_t i = 0; i + 1 < pages.size(); ++i) {
            for (std::size_t b = 0; b < 4; ++b)
                bytes[4 * i + b] = static_cast<std::uint8_t>(pages[1 + i] >> (8 * b));
        }

        entry = {.number = pages[0]};
        std::copy_n(bytes.begin(), m_layout.entry_bytes, entry.bytes.begin());
        return entry.bytes[0] != 0 && std::all_of(bytes.begin() + m_layout.entry_bytes, bytes.end(),
                                                  [](std::uint8_t byte) { return byte == 0; });
    }

    static std::uint32_t load_page(std::span<const std::uint8_t> bytes) {
        return bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<std::uint32_t>(bytes[3]) << 24;
    }

    static constexpr std::size_t header_page() {
        return device_limits::card_first_page;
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

        if (valid && m_ring < 32 && (slot.pending >> m_ring))
            valid = false;

        return Status::Ok;
    }

    Status read_entry(std::size_t position, const CardImage::Header& header, CardImage::Entry& entry) {
        std::array<std::uint32_t, max_entry_pages + 1> words{};
        const auto content = std::span(words).first(m_layout.entry_size());

        if (!read_words(entry_page(position), content))
            return Status::Unreadable;

        if (checksum(header, content.first(content.size() - 1)) != content.back() ||
            !decode(content.first(content.size() - 1), entry))
            return Status::Corrupt;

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
            if (!write_word(m_card, page + i, content[i]))
                return Commit::NotCommitted;
        }

        return write_word(m_card, page + content.size(), checksum(header, content)) ? Commit::Committed
                                                                                     : Commit::Ambiguous;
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

        out = load_page(bytes);
        return true;
    }

    /// Write and read back, retrying as the routing game's card readers do.
    static bool write_word(CardSession& card, std::size_t page, std::uint32_t value) {
        const CardSession::Page bytes{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                      static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};

        for (unsigned attempt = 0; attempt < attempts; ++attempt) {
            CardSession::Page back{};

            if (card.write(page, bytes) && card.read(page, back) && back == bytes)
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
        return plain_checksum(content, {header.run, static_cast<std::uint32_t>(header.card),
                                        static_cast<std::uint32_t>(header.card >> 32)});
    }
};

/// A status's name, as a renderer learns why a card was refused (`Guest::refused`); "Ok" for `Ok`.
constexpr std::string_view name(CardStore::Status status) {
    // In the enumerators' order.
    constexpr std::array<std::string_view, 10> names{"Ok",         "Unsupported", "Undersized", "Locked",
                                                     "Unreadable", "WrongLayout", "WrongCard",  "NoState",
                                                     "Conflict",   "Corrupt"};
    return names[static_cast<std::size_t>(status)];
}

} // namespace bricks::tet::bayou
