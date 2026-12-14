#pragma once

#include "../card_presence.hpp"
#include "../card_workflow.hpp"
#include "bricks/mfrc522.hpp"
#include "bricks/tet/guests/card.hpp"
#include "esp_timer.h"
#include <stdexcept>

namespace bricks::tet::rg_box {

class SelectedCard final : public bayou::CardSession {
  public:
    explicit SelectedCard(MFRC522& reader) : m_session(reader) {
        m_uid.assign(reader.uid.uidByte, reader.uid.uidByte + reader.uid.size);
        std::uint8_t command[3]{0x60, 0, 0}; // NTAG GET_VERSION plus CRC_A.
        if (reader.PCD_CalculateCRC(command, 1, command + 1) != MFRC522Constants::STATUS_OK)
            return;
        std::uint8_t response[10]{};
        std::uint8_t count = sizeof(response);
        if (reader.PCD_TransceiveData(command, sizeof(command), response, &count, nullptr, 0, true) == MFRC522Constants::STATUS_OK
            && count == 10)
            m_pages = ntag_pages(response, 8);
    }
    std::span<const std::uint8_t> uid() const override { return m_uid; }
    std::size_t page_count() const override { return m_pages; }
    bool read(std::size_t page, Page& out) override { return page < m_pages && m_session.read_page(page, out); }
    bool write(std::size_t page, const Page& in) override {
        // TET owns only user pages: never manufacturer, capability, lock or config pages.
        return page >= 4 && m_pages >= 5 && page < m_pages - 5 && m_session.write_page(page, in);
    }
  private:
    bricks::mfrc522::Session m_session;
    CardPresence::Uid m_uid;
    std::size_t m_pages = 0;
};

class CardReader {
  public:
    void init() {
        m_reader.PCD_Init();
        if (!healthy())
            throw std::runtime_error("MFRC522 reader is not responding");
    }
    bool healthy() {
        const auto version = m_driver.PCD_ReadRegister(MFRC522Constants::PCD_Register::VersionReg);
        return version != 0 && version != 0xff;
    }
    bool present() const { return m_presence.present(); }
    void again() { m_presence.again(); }

    /**
     * Visits a card just laid on the reader, once: `visit(card)` says whether the visit stopped short, which this returns;
     * nothing when no card was visited. While `enabled` is false (the device's settings are open, or a hard error stopped
     * the game) a card laid on the reader is not visited.
     */
    template <class Visit> std::optional<bool> poll(bool enabled, Visit&& visit) {
        const auto now = static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
        if (now < m_next_poll)
            return std::nullopt;
        m_next_poll = now + 100;
        if (now >= m_next_health) {
            m_next_health = now + 5000;
            if (!healthy())
                throw std::runtime_error("MFRC522 reader stopped responding");
        }
        std::uint8_t atqa[2]{};
        std::uint8_t size = sizeof(atqa);
        const auto status = m_reader.PICC_WakeupA(atqa, &size);
        if ((status != MFRC522Constants::STATUS_OK && status != MFRC522Constants::STATUS_COLLISION)
            || !m_reader.PICC_ReadCardSerial()) {
            m_presence.observe(std::nullopt);
            return std::nullopt;
        }
        CardPresence::Uid uid(m_reader.uid.uidByte, m_reader.uid.uidByte + m_reader.uid.size);
        if (!m_presence.observe(uid, enabled) || !enabled) {
            m_reader.PICC_HaltA();
            return std::nullopt;
        }
        SelectedCard card(m_reader); // Halts the selected card once the visit is over.
        return visit(card);
    }
  private:
    bricks::mfrc522::DriverSPISoftware m_driver{{GPIO_NUM_19, GPIO_NUM_18, GPIO_NUM_23, GPIO_NUM_5}};
    MFRC522 m_reader{m_driver};
    CardPresence m_presence;
    std::uint64_t m_next_poll = 0;
    std::uint64_t m_next_health = 0;
};

} // namespace bricks::tet::rg_box
