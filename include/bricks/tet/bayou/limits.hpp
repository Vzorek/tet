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
/// Words of one event payload of a game with a full root: the event code plus up to 22 recorded words (inputs, reads,
/// times). Sized from the journal record: one compact checkpoint, a single Chronicler record of `checkpoint_bytes`,
/// must still hold 16 operations whose every word takes five bytes (`session.hpp` asserts it); 24 words would leave
/// 15. A datagram would allow about 275. Frames and records carry a payload only as far as its last word that is not
/// zero, but every window slot stores this many words. See tet/docs/runtime.md#device-limits.
inline constexpr std::size_t payload_words = 23;
/// Capture definitions of one class over all its events.
inline constexpr std::size_t captures = 64;
/// Words of one partial-root runtime record after its code: recorded inputs, reads and game time, a reaction's data or
/// a request's. A record may take a whole datagram (1,447 bytes), whose one-byte varints alone would be 1,445 words;
/// decoding buffers of that many words cost 5.8 KiB each, so the build checks this count besides the bytes. See
/// tet/docs/partial-root-games.md#one-frame-size-check.
inline constexpr std::size_t record_words = 255;
/// Slots of one KeyedCounter LVar: the values of its setup key.
inline constexpr std::size_t keyed_slots = 16;
/// A class's state in bytes, its values at their widths (tet/docs/state-layout.md#budgets): its scalar fields, hidden
/// ones included, then its own LVar components or a game with a full root's timeline number.
inline constexpr std::size_t state_bytes = 256;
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

/// Legs of one transaction, each moving an amount from a field of one side to a field of the other.
inline constexpr std::size_t transaction_legs = 4;
/// Data words one transaction carries from its initiator to its responder.
inline constexpr std::size_t transaction_data_words = 4;
/// Open transactions one device holds in escrow, as initiator or responder; when a new one needs a slot and none is
/// free, the oldest is abandoned.
inline constexpr std::size_t escrows = 4;
/// RAM of one device's transaction tables (`partial::Transactions::bytes`): its escrows, the transactions it closed
/// last, the answers it owes and its responder table, one entry per device of its initiator classes in the setup. A
/// setup that needs more is refused. 464 B are fixed and an initiator takes 16 B, so 2 KiB holds 99 initiators. See
/// tet/docs/neighborhood-interactions.md#limits-1.
inline constexpr std::size_t transaction_bytes = 2048;

} // namespace bricks::tet::bayou::device_limits
