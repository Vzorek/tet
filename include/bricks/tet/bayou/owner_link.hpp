#pragma once

#include "bricks/tet/bayou/delta.hpp"

namespace bricks::tet::bayou {

// The frame budget includes the router header. Transports with more
// framing overhead can supply a smaller DatagramBytes to the link.
inline constexpr std::size_t link_frame_bytes = 192;
inline constexpr std::size_t link_transport_header_bytes = 8;
inline constexpr std::size_t link_datagram_bytes = link_frame_bytes - link_transport_header_bytes;

struct LinkAddress {
    std::uint32_t owner;
    std::uint32_t class_id;
    bool operator==(const LinkAddress&) const = default;
};

// Outer header: tag followed by two little-endian 32-bit identities. The
// inner packet carries the epoch and must occupy the rest of the datagram.
template <std::size_t DatagramBytes = link_datagram_bytes> class LinkEnvelope {
  public:
    static constexpr std::size_t header_bytes = 9;
    static_assert(DatagramBytes > header_bytes && DatagramBytes <= max_datagram_bytes);
    static constexpr std::size_t max_payload_bytes = DatagramBytes - header_bytes;

    struct Frame {
        LinkAddress address;
        std::span<const std::uint8_t> payload;
    };

    static std::span<std::uint8_t> payload_buffer(std::span<std::uint8_t> output) {
        if (output.size() <= header_bytes)
            return {};

        return output.first(std::min(output.size(), DatagramBytes)).subspan(header_bytes);
    }

    // Call after writing the complete inner packet through payload_buffer().
    static bool write_header(LinkAddress address, std::span<std::uint8_t> datagram) {
        if (datagram.size() <= header_bytes || datagram.size() > DatagramBytes)
            return false;

        datagram[0] = tag;
        write_identity(address.owner, datagram.subspan<1, 4>());
        write_identity(address.class_id, datagram.subspan<5, 4>());
        return true;
    }

    static std::optional<Frame> decode(std::span<const std::uint8_t> datagram) {
        if (datagram.size() <= header_bytes || datagram.size() > DatagramBytes || datagram[0] != tag)
            return std::nullopt;

        return Frame{.address = {.owner = read_identity(datagram.subspan<1, 4>()),
                                 .class_id = read_identity(datagram.subspan<5, 4>())},
                     .payload = datagram.subspan(header_bytes)};
    }

  private:
    static constexpr std::uint8_t tag = 0xb4;

    static void write_identity(std::uint32_t value, std::span<std::uint8_t, 4> output) {
        for (std::size_t i = 0; i < output.size(); ++i)
            output[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    static std::uint32_t read_identity(std::span<const std::uint8_t, 4> input) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < input.size(); ++i)
            value |= std::uint32_t{input[i]} << (8 * i);

        return value;
    }
};

struct LinkDatagram {
    std::uint32_t peer;
    std::size_t bytes;
};

// Each owner has a separate two-member epoch roster, with the root at
// origin zero and the owner at origin one. The caller supplies that link's
// store and one shared packet buffer.
template <std::size_t Words, std::size_t DatagramBytes = link_datagram_bytes> class OwnerLink {
    using Scheduler = DeltaScheduler<2, Words, 1>;
    using Envelope = LinkEnvelope<DatagramBytes>;
    static_assert(Scheduler::max_packet_bytes <= Envelope::max_payload_bytes,
                  "Owner link records must fit one addressed datagram");

  public:
    using StableResolver = typename Scheduler::StableResolver;
    static constexpr std::size_t max_packet_bytes = Envelope::header_bytes + Scheduler::max_packet_bytes;

    OwnerLink(Epoch<2> epoch, Origin local, std::uint32_t class_id, DeltaTiming timing = {},
              StableResolver resolver = nullptr)
        : m_scheduler(epoch.epoch, local, timing, resolver), m_address{.owner = epoch.members[1], .class_id = class_id},
          m_peer(epoch.members[local == 0 ? 1 : 0]), m_peer_origin(local == 0 ? 1 : 0),
          m_valid_roster(epoch.authority == 0 && epoch.members[0] != epoch.members[1]) {}

    bool valid() const {
        return m_valid_roster && m_scheduler.valid();
    }

    LinkAddress address() const {
        return m_address;
    }

    std::uint32_t peer() const {
        return m_peer;
    }

    /// Streams operations and commits ahead of the peer's acknowledgments; see `DeltaScheduler::optimistic`.
    void optimistic(bool on) {
        m_scheduler.optimistic(on);
    }

    /// Leaves this side's own operations to the uplink; see `DeltaScheduler::uplinked`.
    void uplinked(bool on) {
        m_scheduler.uplinked(on);
    }

    /// The highest operation of `origin` the peer has acknowledged in its progress.
    std::uint32_t peer_received(Origin origin) const {
        return m_scheduler.peer_received(m_peer_origin, origin);
    }

    template <class Store>
    std::optional<std::size_t> encode_operation(const Store& store, OperationId id, std::span<std::uint8_t> output) const {
        return m_scheduler.encode_operation(store, id, output);
    }

    /// Admits one of the peer's operations as the uplink delivers it; nothing if the bytes are not one.
    template <class Store> auto deliver(Store& store, std::uint32_t now, std::span<const std::uint8_t> bytes) {
        return m_scheduler.deliver(store, m_peer_origin, now, bytes);
    }

    bool observe(std::uint32_t sender) {
        if (!valid() || sender != m_peer || !m_scheduler.observe(m_peer_origin))
            return false;

        m_peer_known = true;
        return true;
    }

    template <class Store>
    bool receive(Store& store, std::uint32_t sender, std::uint32_t now, std::span<const std::uint8_t> bytes) {
        if (!valid() || sender != m_peer)
            return false;

        const auto frame = Envelope::decode(bytes);
        if (!frame || frame->address != m_address)
            return false;

        if (!m_scheduler.receive(store, m_peer_origin, now, frame->payload))
            return false;

        m_peer_known = true;
        return true;
    }

    template <class Store>
    std::optional<LinkDatagram> poll(const Store& store, std::uint32_t now, std::span<std::uint8_t> output) {
        if (!m_peer_known || output.size() < max_packet_bytes)
            return std::nullopt;

        const auto packet = m_scheduler.poll(store, now, Envelope::payload_buffer(output));
        if (!packet)
            return std::nullopt;

        const auto bytes = Envelope::header_bytes + packet->bytes;
        if (!Envelope::write_header(m_address, output.first(bytes)))
            return std::nullopt;

        return LinkDatagram{.peer = m_peer, .bytes = bytes};
    }

  private:
    Scheduler m_scheduler;
    LinkAddress m_address;
    std::uint32_t m_peer;
    Origin m_peer_origin;
    bool m_valid_roster;
    bool m_peer_known = false;
};

// A device shares one send interval and packet buffer across its fixed set
// of links. The callback polls the store and scheduler for the given slot.
// As with Replica and DeltaScheduler, now is nondecreasing session time.
template <std::size_t Slots> class LinkAirtime {
    static_assert(Slots > 0);

  public:
    explicit LinkAirtime(std::uint32_t minimum_ms) : m_minimum_ms(minimum_ms) {}

    template <class Poll>
    std::optional<LinkDatagram> poll(std::uint32_t now, std::span<std::uint8_t> output, Poll&& poll_slot) {
        if (m_minimum_ms == 0 || (m_last_send && (now < *m_last_send || now - *m_last_send < m_minimum_ms)))
            return std::nullopt;

        for (std::size_t offset = 0; offset < Slots; ++offset) {
            const auto index = (m_next + offset) % Slots;
            const auto packet = poll_slot(index, now, output);
            if (!packet)
                continue;

            m_next = (index + 1) % Slots;
            m_last_send = now;
            return packet;
        }

        return std::nullopt;
    }

  private:
    std::uint32_t m_minimum_ms;
    std::size_t m_next = 0;
    std::optional<std::uint32_t> m_last_send;
};

} // namespace bricks::tet::bayou
