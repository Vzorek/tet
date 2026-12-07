#pragma once

#include <array>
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
/// Bytes of one event payload of a game with a full root, in RAM, in the journal and on the radio: the code byte, the
/// mark byte and the recorded values at their widths. One compact checkpoint still holds
/// 16 worst-case operations with it (`session.hpp` asserts it). See tet/docs/state-layout.md#budgets.
inline constexpr std::size_t payload_bytes = 96;
/// Capture definitions of one class over all its events.
inline constexpr std::size_t captures = 64;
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

/// First card page a guest class uses: the user page after page 4, the persistent page (tet/docs/guests.md#card-layout).
inline constexpr std::size_t card_first_page = 5;
/// Card models a guest class has a layout for: NTAG213, NTAG215 and NTAG216, told apart by their page counts.
inline constexpr std::size_t card_models = 3;
/// Each model's page count, as GET_VERSION gives it; its last five pages are configuration, not user memory.
inline constexpr std::array<std::size_t, card_models> card_model_pages{45, 135, 231};
inline constexpr std::size_t card_config_pages = 5;
/// Ring entries on one card; a slot marks the unconfirmed ones in one 32-bit word.
inline constexpr std::size_t card_ring = 32;
/// Bytes of one card event in a ring entry: its code byte and its recorded values at their widths
/// (tet/docs/guests.md#card-layout).
inline constexpr std::size_t card_entry_bytes = 17;
/// Guest classes one host can run.
inline constexpr std::size_t hosted_classes = 4;

/// The default RAM budget of one device's neighbor table (`partial::Neighborhood::bytes`), which a package may set per
/// device type; a full table drops the neighbor heard longest ago. 8 KiB is 5 % of the ~160 KiB a
/// board has free after loading a game; an entry is 26 B and its beacon's bytes, so it holds 240 neighbors that advertise
/// two u32 values, or 163 that advertise six. See tet/docs/neighborhood-interactions.md#limits.
inline constexpr std::size_t neighborhood_bytes = 8192;
/// A neighbor entry without its beacon's bytes (`partial::Neighborhood::Neighbor`).
inline constexpr std::size_t neighbor_bytes = 26;

/// Legs of one transaction, each moving an amount from a field of one side to a field of the other.
inline constexpr std::size_t transaction_legs = 4;
/// Data values one transaction carries from its initiator to its responder, and their bytes at most, four each.
inline constexpr std::size_t transaction_data = 4;
inline constexpr std::size_t transaction_data_bytes = 4 * transaction_data;
/// Open transactions one device holds in escrow, as initiator or responder; when a new one needs a slot and none is
/// free, the oldest is abandoned.
inline constexpr std::size_t escrows = 4;
/// The default RAM budget of one device's transaction tables (`partial::Transactions::bytes`), which a package may set
/// per device type: its escrows, the transactions it closed last, the answers it owes and its
/// responder table, which takes the rest. 508 B are fixed and an initiator takes 15 B, so 2 KiB holds 102 initiators;
/// when they are all taken, an offer from a new initiator is not answered. See
/// tet/docs/neighborhood-interactions.md#limits-1.
inline constexpr std::size_t transaction_bytes = 2048;
/// The fixed part of the transaction tables, and one responder table entry (`partial::Transactions`).
inline constexpr std::size_t transaction_table_bytes = 508;
inline constexpr std::size_t initiator_bytes = 15;

} // namespace bricks::tet::bayou::device_limits
