# Full root

What the root does in a game with a full root: it collects what every device did, orders it, and tells the organizer what does not fit. For what this means in a game, see [State](state.md).

Most of it is in `include/bricks/tet/partial/` (`RootPlay`, `RootViews`) and `shared/` (`Order`, `Held`, `Gossip`).

## Copies of devices

Each device sends the root the records of its [journal](storage.md#the-journal) that say what it did. The root writes each to its own journal (`D`), acknowledges it, and replays it on its copy of that device (`partial/device_view.hpp`). The copy is what the admin page shows, and from it the root publishes the device's `global` values.

The root does not judge an event. A device's own state has one writer, the device, so there is nothing to put right. A [correction](#corrections) the root sends is run by the device too, and comes back as its record.

Each copy is of one admission: the device's class and its *owner number*, the place of its admission plus 2 ([sessions](sessions.md#changing-a-class)). A device whose class changes is admitted again and starts over, and the root makes a new copy. Records name the owner number they were made under (`UplinkFrame::epoch`), and so does each `D` record. The root files a record only in the copy of that number, live and when it boots, so records of an old class never reach the new copy, and the root needs no record of its own to say where a class begins.

A record of a [request](rules.md#gamerequestname---) runs the root's rule for it, as a partial root does, once the record is in the journal: the requests of all devices in the order their records arrive, each device's in its own order. The root writes the rule's record (`Q`) after the device's (`D`), and after a restart replays it, never the request again (`RootPlay::asked`). What the rule changes of values of the game is the root's own write. A request is decided as it arrives and never judged again.

A record that does not replay marks the device *broken*: the root stores what it sends but follows it no more. The admin page says it lost track of it.

## Shared values

Many devices change a [value of the game](state.md#values-of-the-game), and all see one result:

1. A device's event makes a *write*: which value, how it changes, when. The device counts it on top of what it knows and shows it.
2. The write is flooded. Others count it too.
3. The root puts it in its place, by when it happened, and works out the values (`shared/order.hpp`). It keeps the whole session, and the values at each minute, so that a write that comes hours late goes in its right place.
4. The root's *answer* gives the values, and how many writes of each device are in them.
5. Each device takes the answer, and counts on top only the writes it does not contain. An answer comes in as many frames as its devices need (`shared::AnswerFrame`); a device takes it once it has them all (`shared::Pages`). The values of the game are on the first, so a game has at most 177 of them (`device_limits::game_values`).

A device that misses answers shows the last one and the writes it has heard of. The next answer or a neighbor sets it right.

NOTE: order is as good as the devices' clocks: within a second or so.

An event happens after every write its device has heard, so that the root puts it after them too: at most a second after the device's own clock says.

## Values of devices

A class that [`all`](state.md#other-devices) reads has its devices write the numbers in its `global` state as shared values are written: all of them as the device joins, then each change, beside its event's changes of values of the game. The root keeps each device's values at each moment, as it keeps values of the game. Its answer gives each device's last values beside its counter.

A device works out a count from the root's answer and the writes it holds on top. The root works it out at the moment a test is at.

The build lays these values out, and the runtime checks the table as the game's code registers it (`JsGame`, `field(…, 4)` and `field(…, 5)`): a class's fields together, each from 0 to at most 2^31 − 1, in at most 4 bytes of the answer, and every count reading fields of its own class. A package that breaks this does not load.

The table of writes and tests (`shared::Order`) keeps every entry of the session, 16 bytes each. When the session starts it takes what the session is expected to need: one write a device every 30 seconds, with one test each, for the devices of the setup and the game's `expectedHours` (`Order::entries_per_device_hour`). That is about 3 MB in 8 hours at 100 devices. Past that it grows by blocks of 64 KB, so it never needs a second copy of itself. A root without the memory for it stops with `Memory`: at the start, if the expected size does not fit, else when a block does not.

## Conflicts

An event may have tests of these values, or of counts of devices, and its `merge`. When a late write changes what they were, the root tests each event again, at its place in the order.

If one no longer holds, that is a [conflict](state.md#conflicts). Depending on the `application`, the root puts the merge in its place, or asks. A merge changes values of the game only; the device's own state stays as it was, unless the game has [live corrections](#live-corrections). The own values that the event wrote for `all` stay: the root still counts them (`Order::happen`). With live corrections the merge then runs on the device too, and what it changes there reaches the root as the device's next record.

The admin page shows them; so does `conflicts` on the [console](console.md). What the organizer decides is a record too, so a root that loses its power keeps it.

## Invariants

At most once a second the root checks the game's [invariants](rules.md#invariants) on its copies. One that fails twice in a row is a warning. It stops nothing.

## Corrections

While the game is paused, after its first start, `correct` on the console sets values of a device. The root floods the correction each second until the device's record of it (`X`) comes back. What has not arrived when the game goes on, or when [provisioning](sessions.md#provisioning) begins or ends, is no longer sent, and is listed as undelivered. A device that applied it in time and whose record comes later makes it delivered still.

This is the only way to change a device's own state but by the game's rules. With [live corrections](#live-corrections) the organizer corrects at any time, and a merge may change it too.

Each correction names its *phase* (`Timeline::phase`): the pause, or provisioning in it. A device applies it only in that phase. With live corrections, one made outside provisioning, and every merge, names no phase (`Correction::live`) and is applied whenever it arrives. In provisioning the same corrections set values under a partial root too, and of cards (`PartialSession::correct`).

## Publishing

`global` values go from the root from neighbor to neighbor, and again to those who missed them (`radio/publication_traffic.hpp`). A device sees the latest it heard.

## Live corrections

A game with `corrections: "liveCorrections"` is played by the same root and devices. Only who may change a device's own state differs:

- **A merge may change the device's own state.** When it takes the place of an event, by itself or by the organizer, the root sends it to the event's device as a correction (`RootPlay::take_back`): the same `X`, flooded until the device's record of it comes back. It names the event and holds the values the event recorded. The device runs the merge on its own state as it is then, and writes it down as its `X` record; the root runs it there on its copy (`Replay::run_merge`). The merge's changes of values of the game are the root's, in the order, as in the default mode.
- **The organizer corrects a device at any time**, not only while paused (`PartialSession::correct`). A correction is pending until it arrives, also across pauses.

A correction arrives when it arrives: what the device did in between counts before it.

Each merge goes to its device once, the first time it applies. A merge that comes undone later, as a late write makes its test hold again, takes back its changes of values of the game, but not what it changed on the device.

The root keeps in RAM what each event with a merge recorded, until its merge is sent; for an event whose merge never applies, for the whole session.

Tests of the device's own state count as the device saw them, as in the default mode: the root's copy follows the device's own records, corrections included, so it would test them the same.

Everything else is as in the default mode: values of the game, transactions, invariants, counts of devices, pauses and the admin page. A device away from the root plays on and keeps its records in its journal, as any device does.

## On a computer

The full root also runs on a computer, with a board at its USB as its radio: `tet studio` or `tet root`, when the organizer uses
the device at the USB as its gateway ([the root](admin.md#the-root)); the admin service on a laptop (`--full-root`,
[admin page, inside](admin-internals.md#the-hosts)); or the Android app. The computer runs the same root as an `s3-root` (`ComputerRoot` in
`computer/computer_root.hpp`, a `Node` built for the computer), and the board, of any type, in *gateway
mode* (`gateway 1`), runs no game: it keeps its mesh and carries the root's messages over its serial console
(`include/bricks/tet/radio/gateway.hpp`, `devices/common/gateway_mode.hpp`). A board in `gateway 2` [also plays](#a-gateway-that-plays).
To devices on the air the root is a station like any other: its messages are sent and heard by the board's radio, under
the root's own identity, derived from the board's MAC.

- **The mesh stays on the board.** The board passes on others' messages as any device does, and hands the computer each
  message its mesh delivers, with its sender, signal strength and the rest of what the mesh says of it. The computer sends
  each message of the root with its kind, TTL and priority, and the board puts it in its mesh as its own. The lines are in
  [the console](console.md#the-gateway).
- **Clocks.** The root's clock, and so the game's, is the computer's. The board's clock times only its mesh; it says it in
  every answer to the heartbeat.
- **Flow.** The board holds up to 8 of the root's messages until its mesh takes them, the most urgent first. The root
  sends only while the board has room, as it says in each answer, and only while the radio is there: so a message waits in
  the root, as it waits for a busy mesh on a board.
- **Identity.** The root takes its identity from the first board that is its radio: the board's MAC with the locally
  administered bit (`02` of the first byte) flipped, set on every MAC a maker gives (`gateway::root_identity`), and the
  board's device type; it keeps both in the file `root`. The board's mesh sends the root's messages from that second
  address, its *alias*, and takes the alias's messages as its own (`Mesh::Config::alias` of bricks' disnet). The board's
  own MAC stays the board's, for the device it plays as when it [plays too](#a-gateway-that-plays): so a board can be a
  gateway and a player at once, and moving it between the two modes changes neither identity. The root refuses any other
  board later: devices know their root by its MAC. A board that answers the gateway's
  heartbeat as an ordinary device is asked its `status`, for its MAC, and the root's `status` says `root=0` with the
  identity the root would take: the
  admin page makes it the gateway only once the organizer has picked it and agreed ([the root](admin.md#the-root)). Agreed
  (`root 1 now`), the board is told `gateway 1`, or `gateway 2` when the organizer chose a gateway that plays, which
  restarts it as one. A gateway of this root in the other mode is told the mode wanted (`ComputerRoot::Config::plays`),
  at most every 10 s. The organizer decides; the root never takes a board by itself, not even its own board when it
  answers as an ordinary device again (after `gateway 0`, or flashed anew). The organizer picks its use again on the
  admin page and agrees, also with a game made ready, since the root stays the same: `make-root` then sends `root 1 now`
  to a root on a computer whose radio is not there, and the board is told its mode.
- **Storage.** The root's journal and library are in the workspace, in `full-root/`. The journal is the file `journal`
  (32 MB), kept as Chronicler keeps a partition, every write written through and flushed each pass (`FilePartition`, with
  the partition API of `computer/flash/`). The library is the folder `library`, a file per object as on a board
  ([the library's files](storage.md#files)), counted as 2 MB of 4 KB blocks (`DirectoryFileStore`). Its hard errors go to
  `failures`. A restarted service replays the journal, as a board does at boot.
- **Unplugged.** Without an answer from the board for 2 s, the radio is lost. The root goes on, as a root out of everyone's
  reach: it says nothing and hears nothing, devices keep their records and pass them on when they hear it again, and the
  admin page still shows what it has. `status` says `link=down`, and the warning says that the radio is unplugged. The
  service opens the port again each second; once the board answers, the root goes on through it. The board, without a line
  from the computer for 2 s, stops sending what it hears.

The serial line limits what the root hears and says: an `s3-root` takes every frame from its own radio, the computer only
what the line carries. The `semaphore`'s USB carries far more than the air; the USB-UART bridge of a Logic board or a `robodeck` runs at 115200
baud, about 8 KB of messages a second each way after base64, which a crowd of devices near the root fills.

The Android app runs the same root with **Full root** in place of **USB root** (`ComputerRootConsole::transfer`), its files
in the app's workspace. The app opens only Espressif's own USB, so its radio is a `semaphore`. The page without a service
drives a board's root only.

### A gateway that plays

A board in `gateway 2` is a gateway and an ordinary device at once: it runs its game, its journal and its screen as any
device does, beside the forwarding of the root's messages (`gateway_mode::Play`, `gateway::Board::play`). The device it
plays as has the board's MAC and joins, plays and is set up as any other device; the root on the computer has its derived
identity.

- **Over the line, not the air.** The root's messages reach the board's device over the serial line, as the board
  takes them, and the device's own messages reach the root as a `TET RX` line the board writes as it sends them: the mesh
  never delivers a station's own messages to itself. Each is heard as if next to its sender (at -20 dBm, no hop), so the
  root and the board's device are always in each other's reach, at touch distance. Messages of others reach both, the
  board's device and, through the line, the root.
- **The air.** Others hear the two as two stations of one radio. The board drops the copies of both that come back.
- **Its own commands.** The board's console answers as an ordinary device's, with `gateway=2` and the gateway's fields in
  `status`. It cannot become a root: `root` is refused, and its root buttons do nothing.
- **Unplugged.** The board plays on as an ordinary device out of its root's reach; the root goes on as above.
- **Test aids.** `isolate` cuts the line too: an isolated board's device does not reach the root, nor the root it, over
  the line or the air. `hear` and `loss` act on the radio alone.

## See

- [State](state.md): groups, conditions and merges in a game.
- [Radio](radio.md#with-a-full-root): the messages.
- [Storage](storage.md): the records.
