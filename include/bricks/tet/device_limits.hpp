#pragma once

#include <array>
#include <cstddef>

/**
 * Per-game capacities of the device firmware. Games are cached and loaded at run time, so a game must fit the limits
 * the firmware was built with. The TypeScript build refuses games that exceed them (`ts/analysis/device-limits.ts`,
 * compared with this file by `device-limits.test.ts`). Sizes and reasons: docs/errors.md.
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
/// 16 worst-case operations with it (`session.hpp` asserts it). See docs/errors.md.
inline constexpr std::size_t payload_bytes = 96;
/// Capture definitions of one class over all its events and transaction rules. The routing game's truck needs 91: its
/// visit is 23 `onEnter` arms, each binding its router and reading its values (63), and each of its 7 cargo transactions
/// has a request and an accept check that read the answer's amount and the word it sends (28). A capture costs about
/// 82 B of RAM in each loaded class.
inline constexpr std::size_t captures = 96;
/// Entries of one `keyed` or `indexed` value of the game.
inline constexpr std::size_t entries = 16;
/// Values of the game of one package: the first page of the root's answer holds all of them, eight bytes each
/// (`shared::AnswerFrame`).
inline constexpr std::size_t game_values = 177;
/// A class's state in bytes, its values at their widths (docs/errors.md): its scalar fields, hidden
/// ones included, then its own LVar components or a game with a full root's timeline number.
inline constexpr std::size_t state_bytes = 256;

/// First card page a guest class uses: the user page after page 4, the persistent page (docs/storage.md).
inline constexpr std::size_t card_first_page = 5;
/// Card models a guest class has a layout for: NTAG213, NTAG215 and NTAG216, told apart by their page counts.
inline constexpr std::size_t card_models = 3;
/// Each model's page count, as GET_VERSION gives it; its last five pages are configuration, not user memory.
inline constexpr std::array<std::size_t, card_models> card_model_pages{45, 135, 231};
inline constexpr std::size_t card_config_pages = 5;

/// The default RAM budget of one device's neighbor table (`partial::Neighborhood::bytes`), which a package may set per
/// device type; a full table drops the neighbor heard longest ago. 8 KiB is 5 % of the ~160 KiB a
/// board has free after loading a game; an entry is 26 B and its beacon's bytes, so it holds 240 neighbors that advertise
/// two u32 values, or 163 that advertise six. See docs/errors.md.
inline constexpr std::size_t neighborhood_bytes = 8192;
/// A neighbor entry without its beacon's bytes (`partial::Neighborhood::Neighbor`).
inline constexpr std::size_t neighbor_bytes = 26;

/// Values of one side that a transaction holds back changes of.
inline constexpr std::size_t transaction_changes = 8;
/// Data values one transaction carries from its initiator to its responder, and their bytes at most, four each.
inline constexpr std::size_t transaction_data = 4;
inline constexpr std::size_t transaction_data_bytes = 4 * transaction_data;
/// Entries of one transaction's offer, and of its answer, and their bytes at most, four each: the initiator sends the
/// offer after the data, the responder the answer with its accept.
inline constexpr std::size_t transaction_message = 4;
inline constexpr std::size_t transaction_message_bytes = 4 * transaction_message;
/// The words of one transaction: its data, its offer and its answer.
inline constexpr std::size_t transaction_word_bytes = transaction_data_bytes + 2 * transaction_message_bytes;
/// Bytes of the writes one held part of a transaction holds back of values that are not amounts (a device id, a Flag,
/// a Max, a timer, a container), as its held mark and its ending record them.
inline constexpr std::size_t held_write_bytes = 48;
/// Sides one class takes in transactions, each an initiator's or a responder's part of one (`JsGame`'s table).
inline constexpr std::size_t transaction_sides = 16;
/// Open transactions one device holds in escrow, as initiator or responder. When none is free, an initiator's new one
/// gives up its oldest, and a responder leaves the offer unanswered.
inline constexpr std::size_t escrows = 4;
/// The default RAM budget of one device's transaction tables (`partial::Transactions::bytes`), which a package may set
/// per device type: its escrows, the transactions it closed last, the answers it owes and its
/// responder table, which takes the rest. 1036 B are fixed and an initiator takes 15 B, so 2 KiB holds 67 initiators;
/// when they are all taken, an offer from a new initiator is not answered. See
/// docs/errors.md.
inline constexpr std::size_t transaction_bytes = 2048;
/// The fixed part of the transaction tables, and one responder table entry (`partial::Transactions`).
inline constexpr std::size_t transaction_table_bytes = 1036;
inline constexpr std::size_t initiator_bytes = 15;

} // namespace bricks::tet::bayou::device_limits
