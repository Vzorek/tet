#pragma once

#include <cstddef>

/**
 * Per-game capacities of the device firmware. Games are cached and loaded at run time, so a game must fit the limits
 * the firmware was built with. The TypeScript build refuses games that exceed them (`tet/ts/analysis/device-limits.ts`,
 * compared with this file by `device-limits.test.ts`). Sizes and reasons: tet/docs/runtime.md#device-limits.
 */
namespace bricks::tet::bayou::device_limits {

/// Scalar fields of one class, environment fields included.
inline constexpr std::size_t fields = 64;
/// Monotonic fields of one class, environment fields included.
inline constexpr std::size_t targets = 8;
/// Events of one class.
inline constexpr std::size_t events = 64;
/// Words of one event payload: the event code plus up to seven recorded input words. Every window slot stores this
/// many words; variable-size storage would change only this constant and the RAM of a window slot.
inline constexpr std::size_t payload_words = 8;
/// Capture definitions of one class over all its events.
inline constexpr std::size_t captures = 64;
/// Words of one partial-root runtime record after its code: recorded inputs, reads and game time. A record's varint
/// words take at most 182 bytes of a 184-byte datagram, so it never decodes to more. See
/// tet/docs/partial-root-games.md.
inline constexpr std::size_t record_words = 182;
/// Slots of one KeyedCounter LVar: the values of its setup key.
inline constexpr std::size_t keyed_slots = 16;
/// Members of one owner history: the root and the owner.
inline constexpr std::size_t members = 2;
/// Operation slots of one owner history (RAM). Checkpoint bytes, not slots, decide how many are admitted.
inline constexpr std::size_t window = 128;
/// Seals one owner history retains between compactions.
inline constexpr std::size_t seals = 8;
/// Largest checkpoint: one Chronicler record. A checkpoint is never split over several records.
inline constexpr std::size_t checkpoint_bytes = 4079;

/// First card page a guest class may use: the first user page of MIFARE Ultralight and NTAG21x cards.
inline constexpr std::size_t card_first_page = 4;
/// Card pages a guest class may use from `card_first_page`: pages 4 to 100, as the routing game's cards.
inline constexpr std::size_t card_pages = 97;
/// Ring entries on one card; a slot marks the unconfirmed ones in one 32-bit word.
inline constexpr std::size_t card_ring = 32;
/// Payload words of one card event: the event code plus up to four recorded input words. A bridge report carries
/// them with three words of its own in one event payload.
inline constexpr std::size_t card_payload_words = 5;
/// Guest classes one host can run.
inline constexpr std::size_t hosted_classes = 4;

/// RAM of one device's neighbor table (`partial::Neighborhood::bytes`), sized from the setup when a run loads: a setup
/// that needs more is refused. 8 KiB is 5 % of the ~160 KiB a board has free after loading a game; it holds 204
/// neighbors that advertise two values (40 B each), or 113 that advertise six (72 B). See
/// tet/docs/neighborhood-interactions.md#limits.
inline constexpr std::size_t neighborhood_bytes = 8192;

} // namespace bricks::tet::bayou::device_limits
