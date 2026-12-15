# Storage

What a device keeps when its power goes, and how games and setups are stored. This is for those who change Tet; nothing here needs care while playing.

A device keeps two things: a *library* of games and setups, and a *journal* of the session.

## Partitions

- **`tet_journal`**: the device's journal.
- **`tet_root_journal`**: the root's journal, used only while the device is the root, and begun anew as it becomes the root
  ([what it keeps](devices.md#what-it-keeps)). As a root it also reads the last command in `tet_journal` (`NodeStorage::device_journal`).
- **`tet_lib`**: the library, a LittleFS file system, one file per object ([the library](#the-library)). It is mounted
  at `/tet_lib` when the library is first read (`devices/common/library_files.hpp`), and formatted when it does not mount,
  as after an erase or a reflash from older firmware.
- **`tet_failures`**: the [hard errors](troubleshooting.md#a-device-shows-an-error), 128 records of 64 bytes (`FailureLog`,
  `failure_log.hpp`), each numbered one above the last. One is written when a hard error stops a session, at most once per
  session and code, without allocating. When the log is full, the next record erases the oldest 4 KiB sector (64 records) and
  takes its place: the device keeps booting, and `status` counts the records dropped (`dropped=`, the oldest number left less
  one). This was chosen over refusing to boot: a log that stops a device in the field costs more than the diagnosis it
  keeps. `wipe` does not erase it; erasing the partition from a computer starts the count again.
- **`nvs`**: the class it declares, the class the organizer stored on it, its name, and whether it is the root (`root`: 0 no,
  1 yes, 2 made the root by `root 1` for the next boot; `RootSetting`).

The device's journal has 576 KB on a `semaphore`, a Logic board, a `robodeck` and an `rg_box`, 1 MB on an `s3-root`; the root's
journal 832 KB on a `semaphore`, a Logic board and a `robodeck`, 576 KB on an `rg_box`, 9.9 MB on an `s3-root`; the library
512 KB, or 2 MB on an `s3-root`. A root on a computer keeps the journal as a file, `journal` of 32 MB, and the library as
the files of a folder, `library`, counted as 2 MB, in the workspace's `full-root/`
([on a computer](full-root.md#on-a-computer)).

### In the simulator

A simulated device has one journal, of the size its board has, by its `deviceType`: the root's journal for the root, the
scenario's first device, else the device's own. A full root runs alone only on an `s3-root`; on another board it runs on a
computer, with a journal of 32 MB. A `deviceType` that is no board, as `generic` or one the game names, has the smallest
journal of the boards it could be: 576 KB for a device or a partial root, an `s3-root`'s 9.9 MB for a full root. The
sizes are in `include/bricks/tet/journal_sizes.hpp`, which the simulator, the computer's root and `tet test --explore`
(by the engine's `journalBytes`) take them from; `tooling.test.mjs` compares them with the boards' `partitions.csv`.

## The library

Games, setups and the root's notes are *objects* (`objects.hpp`). Its first byte is its kind, and the next two its [format version](#format-version). A game never changes; its id is the first 8 bytes of its SHA-256, so every device can check what it got. A setup's id is its number (`setup_id`), and notes have the number of their setup (`notes_id`): one stored under a number already used replaces the old one (`stored_id`, `Library::put`). What the current session needs is never thrown away: its setup and game are pinned (`Library::pin`). When a new object does not fit, the library drops the game used least recently that is not pinned, then the next, until it fits; setups and notes are never dropped, so a library full of them refuses the new object (`Library::put`). A device whose library refuses the setup or the game it fetched for the session stops with the hard error `StorageFull` ("library full: …"), and does not fetch that object again until the register or its library changes (`Replicator::full`); `wipelib` makes room.

### Files

The library keeps each object in a file of its own (`Library`, `library.hpp`), named by its kind and id: `g-` and the
game's id in 16 hex digits, `s-` and a setup's number, `n-` and the number of the setup the notes are of. Every name is in
one folder: in LittleFS each folder costs a metadata pair, two blocks of 4 KB. At boot the library lists the folder and
indexes what it finds, without reading the files.

- **Writing.** An object is written whole to `<name>.new`, synced, and renamed over `<name>`. A power cut leaves either
  the old file or the new one whole; boot removes any `.new` file it finds. A setup or notes put under a used number
  replace the old file in the rename.
- **Use order.** The file `lru` holds the ids of the games, 8 bytes each, least recently used first. It is rewritten
  the same way when a game is stored or used (`Library::touch`, at each load of a session) and after games are dropped. A
  game it does not list, as after a cut between the game's rename and its own, counts as the least recently used. A
  library too full to rewrite it keeps the order in memory until the next restart.
- **Room.** LittleFS gives a file whole blocks of 4 KB, each less the pointers of its skip list, and needs room of its
  own to split a metadata pair. An object counts as the blocks it takes (`BlockModel`), and is stored only if the free
  space, as LittleFS counts it (`esp_littlefs_info`), holds those and 3 blocks more (`Library::reserve_blocks`). Its
  old file, under a used number, is not counted as freed, as both exist until the rename. The games to drop are chosen
  by that count before any is dropped, so a refused object drops nothing; they are then dropped one at a time, and
  dropping stops once the object fits.
- **The seam.** `Library` reads and writes through `FileStore` (`file_store.hpp`): list, ranged read, whole write,
  rename, remove, free space. A board's store is `LittleFsFiles`, POSIX calls on the mounted partition; a computer's
  root uses `DirectoryFileStore` on a folder; tests and the simulator `MemoryFileStore`, which counts blocks as LittleFS
  does and can cut the power after any change.

This replaced two partitions, each an append-only Chronicler journal of the objects cut into records, compacted into
the other with a commit record when one was full. One file per object costs a block for the smallest setup where a
record cost its bytes, and LittleFS checks no file's bytes, where each record had a checksum; a game's bytes are
checked against its id when another device fetches it. In return the library has the room of both halves, no
compaction rewrites every kept object, and nothing at boot reads the objects. The library is the device's own: no
format that another device reads changed, so the [format version](#format-version) stayed. Older firmware's library
is not carried over: the first boot formats `tet_lib` empty.

Numbers are little endian. `strN` is a length in N bits and then UTF-8 text. `values` is a byte with their count, and for each its key and value, 4 bytes each; a key is made of its name (`setup-keys.ts`).

### Setup

```
'S'  u16 format version  u16 number  str16 name  str16 game  values the game's
u8 lists × { u32 key, u8 names × str8 }
u16 rows × { u8 match (bit 0 MAC, 1 name, 2 UID, 3 colour, 4 marking, 5 of a device; 6 alone: manual),
             [6 B MAC or UID] [str8 name] [u8 colour] [u16 marking],
             str8 class, values }
```

It names its game, not one version of it. The number is from 1 to 65535. A manual row matches nothing: it names a class
whose devices the organizer links by hand, which take its values ([setups](setups.md#a-setup-file)). A row of devices by
colour or marking names neither 0, a device's default.

### Notes

Only on the root: what the organizer said of the devices of one setup.

```
'D'  u16 format version  u16 setup number
u16 devices × { 6 B MAC, u8 which follow (bit 0 class, 1 place, 2 nickname),
                [str8 class] [str8 map, u16 x, u16 y] [str8 nickname] }
```

### Game

A *package*, at most 64 KB. `runtime-package.ts` writes it, and `package.hpp` reads it.

```
'G'  u16 format version  str16 name  u32 revision  u8 corrections and late pause  u8 full root
u32 hash of the setup's values
u16 values   × { u32 key, str8 name, u8 kind, u32 min, u32 max, u8 labels × { str8, u32 } }
u8  environment × { u32 code, u8 kind, u32, u32 }
u16 classes  × { str16 name, u8 flags, what it hears and hosts,
                 u8 needed values × u16, str32 JavaScript }
u16 screens  × { u16 class, str8 device type, str32 JavaScript }
u8  device types × { str8, i8 touch, i8 near, u16 and u16 bytes for tables }
u8  published values × { u32 code, u8 width }
u8  hours  u32 ms before a merge marked auto applies
str32 invariants, as JavaScript
u8  schedule steps × { u8 action, u8 clock, u8 flags (prepared, time from a setup value), u32 seconds or setup key }
u8  late timeline events × { u8 type, u8 late (1 atItsTimeIfAlone, 2 atItsTime) }
```

The byte of corrections and late pause: b1–b2 corrections, b3–b4 the late pause (0 now, 1 atItsTimeIfAlone, 2 atItsTime). A timeline event not listed is taken now.

A device reads only its own class and screen, and those of the cards it hosts, as a board has no room for all of it.
The JavaScript of each class declares the format version too (`configure`), and a device runs none of another.

## Format version

One number, `format_version` in `include/bricks/tet/format.hpp`, versions every format a device reads but may not have
written itself with its own firmware: packages and the JavaScript in them, setups and notes, the register a root sends,
and the session control in the journal (its marker is `TC` and the version). Its low byte also versions the frames by
which devices fetch objects from one another (`Replicator`). `ts/analysis/format.ts` says the same
number for the build (`ts/test/format.test.ts` checks it), which writes it into every package.

Whoever changes one of these formats bumps the number in the same change, in both files. Nothing reads another version:
a device refuses the bytes whole, before reading anything else of them, and keeps what it had.

- **A game** of another version is refused by `put`: `TET ERROR put: this game needs Tet format 7; this device has
  format 6: reflash this device with a newer Tet`, or for an older game `rebuild it with this Tet`. The admin page reads
  the root's version from `status` (`format=`) and refuses such a game before it sends it ([admin](admin.md)).
- **A setup** or **notes** of another version are refused by `put`; one stored by older firmware is not loaded.
- **A register** of another version is not taken: the device keeps its own session and warns, in `status`
  (`warning=`) and with `TET WARNING`, that the root's session needs another version and which to reflash.
- **A journal** of another version stops the boot (`TET FAIL boot: the journal is of another Tet format …: erase it with
  wipe`).

## State

A class's state is at most 256 bytes in one block (`layout.ts`). A number takes the width its range needs: 1, 2 or 4 bytes; a Flag 1; a device id 6. Containers pack their elements in bits. Most records and radio messages hold values at the same widths.

## The journal

One list of records, only ever added to (`device_journal.hpp`), kept by the component Chronicler. After a power cut the device replays it, and is where it was, but for ticks of the last 10 seconds. Chronicler tells the journal's sessions apart by an 8-bit number, one more for each session begun (`BasicDeviceJournal::start_session`), so on a root whose journal still holds records of a session 256 runs earlier, those could be mistaken for the current run's. Each record is one letter and then:

- **`S`**, **`K`**: a session begins; the register again, and on a device the class the root linked it to in this session. **`I`**: what was added to it. **`T`**: the time.
- **`M`**: an admission, one record each, kept for the session: on the root every device it admitted, on another device its own, each with its owner number.
- **`E`**: an event: when, which, and all it read.
- **`C`**: many ticks at once.

A tick costs a record each time it fires, unless its firings merge into a `C`: those that change only the device's own state, under either kind of root; merging stops only while the journal is full. A run is journaled when it closes, so a power cut loses the merged firings of the open run, up to its merge window (10 s by default; `maxMerge`). This is accepted: keeping them would need a change to the journal format. An `E` of a tick takes some 9 bytes and what it records, so a tick every 100 ms fills about 316 KB an hour, and a 576 KB journal in under 2 hours; once a second, in about 18. The build warns of a tick under a second apart (`GAME1025`, `tick-cost.ts`).
- **`L`**: a timeline event and what it did: its number, type, game time, a byte of flags (b0 whether the class's reaction applied, b1–b3 its kind: applied, held pending until its time, begun, ended, or dropped as its entry was cancelled) and its data. A [lasting event's](sessions.md#lasting-events) end is an `L` of the end's type and kind ended; a [prepared](sessions.md#the-games-schedule) event's an `L` pending, then one begun or dropped.
- **`R`**: a request, or the end of a transaction, which is numbered 0 and not sent to a partial root; it holds the trade's data and messages. A refused or declined trade has none, but for a held part's decline. **`H`**: a held part of one, a promise to write its response, or to wait for the initiator's decision on a tested answer: the offer and answer it accepted, the physical values its response read and its game time, from which a reboot makes its changes again; written again after a snapshot, it carries the changes instead, and a power cut between the two [loses the promise](architecture.md#two-devices-at-once). An ending, and an `H` with changes, hold the part's changes: their bytes, the differences of its numbers, then its other writes, each its kind, its target and its value ([architecture](architecture.md#two-devices-at-once)).
- **`V`**: what a card did here; under a partial root only with a late setting ([only what a game uses](architecture.md#only-what-a-game-uses)).
- **`W`**: a write, what one event changed of values of the game and of the device's own values that [`all`](state.md#other-devices) reads: its number, when, the event, and 6 bytes for each change, 16 bytes for one. The device is the journal's own, so it is not named. A write that a power cut parted from its `E` is made again at boot, the same: same number, time and changes. **`A`**: a page of the root's last answer, one record each.
- **`X`**: a correction: values the organizer set, or with `"liveCorrections"` a merge the root sent, to run on the device's own state.
- **`U`**: the [late entries](sessions.md#late-entries) the device placed at their time: when, then each pause (from, until, its game time) or timeline event (its time, number, game time), or a lasting event's end (the session time its game time is reached, its number, that game time). A replay plays the records before it again with them, and those after it on the state that gives.
- **`P`**: a snapshot of the state, so that a restart need not replay what is older, with the timeline events underway or pending (`bayou::Ongoing`, at most 24, each its number, type, whether begun and up to 16 bytes of data).

The root's own (`partial/root_records.hpp`): **`Q`** a request it took, also from a device's record with a full root, **`E`** its own event, an organizer's input, a timer or one firing of the game's `every`, **`D`** a record of another device with its owner number (boot gives it only to the view of that number), **`J`** what the organizer decided about a conflict, **`W`** a write of any device as it was counted, with the device's 6-byte id (`CountedWrite`), and **`X`**, **`P`**.

With a partial root, a device keeps all records of the session; with a full root, until the root has them. With no room left it stops with `StorageFull`.

NOTE: a full root's journal holds all devices' records, about 14 KB an hour for each. It warns when the session might not fit.

## Cards

A card has two copies of its state, written in turns, each with a number and a checksum; the newer good one counts (`guests/card.hpp`). Page 4 holds its [colour and marking](cards.md), which stay from game to game.

## Erasing

`wipe` on the console erases the session and the library; `wipelib` the library only, as its whole partition, which the
next boot formats; `idf.py erase-flash` also the rest. After a reflash that
changes the [format version](#format-version), erase: the device does not boot with a journal of another version, and
does not load the games and setups of one.

## See

- [Sessions](sessions.md): what objects are for.
- [Porting](porting.md): storage on another device.
- [Compiler](compiler.md): what makes the package.
