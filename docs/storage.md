# Storage

What a device keeps when its power goes, and how games and setups are stored. This is for those who change Tet; nothing here needs care while playing.

A device keeps two things: a *library* of games, and a *journal* of the run.

## Partitions

- **`tet_journal`**: the journal.
- **`tet_lib_a`**, **`tet_lib_b`**: the library. Two, so that one can be rewritten while the other holds.
- **`tet_failures`**: the [hard errors](troubleshooting.md#a-device-shows-an-error), up to 128. A device whose log is full does not start.
- **`tet_archive`**: on an `s3-root`, for games with `remoteReconciliation: "always"`.
- **`nvs`**: the device's class, its name, and whether it is the root.

A journal has 576 KB on a `semaphore`, a `logic2`, a `robodeck` and an `rg_box`, 7 MB on an `s3-root`; the library 2 × 256 KB or 2 × 1 MB.

## The library

Games, setups and sessions are *objects* (`objects.hpp`). An object never changes. Its id is the first 8 bytes of its SHA-256, so every device can check what it got. Its first byte is its kind. What the current run needs is never thrown away.

Numbers are little endian. `strN` is a length in N bits and then UTF-8 text. `values` is a byte with their count, and for each its key and value, 4 bytes each; a key is made of its name (`setup-keys.ts`).

### Setup

```
'S'  str16 name  u32 revision  str16 game  values the game's
u16 rows × { u8 match (bit 0 MAC, 1 name, 2 UID, 3 colour, 4 marking),
             [6 B MAC or UID] [str8 name] [u8 colour] [u16 marking],
             str8 class, values }
u8 devices × what was linked by hand: class, place, nickname
```

It names its game, not one version of it. The newest revision of a name counts.

### Session

```
'N'  u64 random  u64 game  u64 setup  u64 root  u8 full root
u8 values × { u32 code, u32 value }    the environment's values at the start
```

### Game

A *package*, at most 64 KB. `runtime-package.ts` writes it, and `package.hpp` reads it.

```
'G'  str16 name  u32 revision  u8 reconciliation and pause  u8 full root  u8 2, or 1 for "always"
u32 hash of the setup's values
u16 values   × { u32 key, str8 name, u8 kind, u32 min, u32 max, u8 labels × { str8, u32 } }
u8  environment × { u32 code, u8 kind, u32, u32 }
u16 classes  × { str16 name, u8 flags, what it hears and hosts,
                 u8 needed values × u16, str32 JavaScript }
u16 screens  × { u16 class, str8 device type, str32 JavaScript }
u8  device types × { str8, i8 touch, i8 near, u16 and u16 bytes for tables }
u8  published values × { u32 code, u8 width }
u8  hours
str32 invariants, as JavaScript
```

A device reads only its own class and screen, and those of the cards it hosts, as a board has no room for all of it.

## State

A class's state is at most 256 bytes in one block (`layout.ts`). A number takes the width its range needs: 1, 2 or 4 bytes; a Flag 1; a device id 6. Containers pack their elements in bits. Most records and radio messages hold values at the same widths.

## The journal

One list of records, only ever added to (`device_journal.hpp`), kept by the component Chronicler. After a power cut the device replays it, and is where it was, but for ticks of the last 10 seconds. Each record is one letter and then:

- **`S`**, **`K`**: a run begins; the register again. **`I`**: what was added to it. **`T`**: the time.
- **`E`**: an event: when, which, and all it read.
- **`C`**: many ticks at once.
- **`L`**: a timeline event and what it did.
- **`R`**: a request, or the end of a transaction. **`H`**: a promise to give something in one.
- **`V`**: what a card did here.
- **`W`**: a change of a shared value. **`A`**: the root's last answer.
- **`X`**: a correction.
- **`P`**: a snapshot of the state, so that a restart need not replay what is older.
- **`B`**: with `"always"`, in place of all these but the first four.

The root's own (`partial/root_records.hpp`): **`Q`** a request it took, **`E`** its own event, **`D`** a record of another device, **`J`** what the organizer decided about a conflict, and **`W`**, **`X`**, **`P`**.

With a partial root, a device keeps all records of the run; with a full root, until the root has them. With no room left it stops with `StorageFull`.

NOTE: a full root's journal holds all devices' records, about 14 KB an hour for each. It warns when the run might not fit.

## Cards

A card has two copies of its state, written in turns, each with a number and a checksum; the newer good one counts (`guests/card.hpp`). Page 4 holds its [colour and marking](cards.md), which stay from game to game.

## Erasing

`wipe` on the console erases the run and the library; `idf.py erase-flash` also the rest. Formats change between versions of Tet: erase then, as a device may not start with an older one, or stop with `Journal` or `Package`.

## See

- [Runs](runs.md): what objects are for.
- [Porting](porting.md): storage on another device.
- [Compiler](compiler.md): what makes the package.
