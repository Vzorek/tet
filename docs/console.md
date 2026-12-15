# Console

For debugging. To run a game, use the [admin page](admin.md); to build and install one, Studio or the [`tet` tool](tet.md).

Connect the device to a computer by USB (an `s3-root` at its UART connector) and open its serial port, at 115200 baud.

One command per line, its words separated by spaces. A line ends with a newline; a carriage return alone does nothing.

Numbers are hexadecimal without `0x`, in commands and in `TET OK` answers. An entry says where they are decimal. A `<mac>` is a device's id, 12 digits.

A command marked *root* works only on the root, with a session loaded (not for `create`). One marked *full root* also needs a full root: an `s3-root` set as root, or a [root on a computer](#a-root-on-a-computer), playing a game with a full root.

## Answers

- **`TET OK <command> <result>`**: done. The result is `0` where the entry names none.
- **`TET ERROR <command>: <reason>`**: refused.

Some commands print more lines first; [others](#lines-a-device-prints-by-itself) may come in between.

NOTE: `TET ERROR <Name>` without a colon is no answer: a hard error stopped the game ([troubleshooting](troubleshooting.md)).

## State of the device

### `status`

Prints one line, `TET STATUS <field>=<value> ...`, and no `TET OK`. Numbers are decimal unless marked.

- **`mac`**, **`root`**: the device's id; 1 if it is the root, 0 also while a former root listens at boot ([falling back](devices.md#falling-back)).
- **`capability`**: the root it can be alone, `partial` or `full`.
- **`format`**: the [format version](storage.md#format-version) of its firmware: the games, setups and sessions it reads.
- **`seq`**: the number of the root's last command that it knows, 0 before the first.
- **`session`**, **`setup`**, **`game`**: the session's number, its setup's number and its game's id, hexadecimal; 0 for nothing.
- **`running`**: 0 while paused, by the timeline and this device's clock: a [scheduled](sessions.md#scheduled-starts-and-pauses) start or pause counts once its time came.
- **`started`**: 1 once a start is in the timeline, also one scheduled for later; 0 before, and without a session.
- **`provisioning`**: 1 in [provisioning](sessions.md#provisioning).
- **`timeline`**: entries/bytes.
- **`clock`**, **`time`**: 1 if it knows the session's clock; that clock, in ms.
- **`error`**: the hard error that stopped the game, or `none`.
- **`problem`**, **`warning`**: in quotes: why nothing plays here; what the organizer should know.
- **`items`**: objects in the library.
- **`received`**, **`overflowed`**: packets heard; packets lost because too many came at once.
- **`sent`**: packets sent, `<kind>:<count>,...`, the kind (first byte) hexadecimal.
- **`ttl`**: how many hops a flooded packet travels at most.
- **`radio`**: the radio's power, in dBm: 20 for games, 2 on the bench ([radio power](devices.md#radio-power)).
- **`hear`**, **`loss`**: whom it hears, `all`, `none` (isolated) or their addresses; the percentage of packets it loses. See
  [for tests](#for-tests).
- **`heap`**, **`minheap`**, **`block`**, **`stack`**: bytes free: now, the least ever, in the largest block, the least ever on the main task's stack.
- **`loop_us`**: longest pass of the main loop since the last `status`, in µs.
- **`uptime`**: ms since boot.
- **`reset`**: why it booted, as ESP-IDF's `esp_reset_reason_t`; 7 after the task watchdog restarted it.
- **`failures`**, **`dropped`**: records in the failure log; records it overwrote since it was erased.
- **`node_us`**, **`tick_us`**, **`command_us`**: not on `rg_box`: the longest radio and game pass, the longest drawing of the screen, the last command.
- **`internal`**, **`mininternal`**, **`psram`**, **`journal`**: `s3-root` only: internal RAM free now and at least; PSRAM free/total; the journal's records/bytes.

### `state`

Prints one line, `TET STATE <name>=<value> ...`: the state this device has, whether its device adapter reads it or not ([screens](screens.md#the-devices-state)), in the order of the class's groups: its class's own, and the game's values kept as LVars, as this device heard them. A number as it is, a Flag 0 or 1, a list as its size, `#<n>`. Nothing after `TET STATE` without a game, or without a device adapter. What the device shows is the board's: a render [calls](screens.md#what-a-device-can-do) its API and returns nothing to print.

### `peers`

Prints `TET PEER <mac> <type> root=<0|1> <n> ms ago` for each device heard. `rg_box` also prints `TET IDENTIFIED <mac> <name>` for each. Result: how many.

### `failures`

Prints the failure log, oldest first: `TET FAILURE <error> session=<session> uptime=<ms> <reason>`. Result: how many places of the log are used. A full log overwrites its oldest records ([storage](storage.md#partitions)).

### `root <0|1> [now]`

- **`root 1 now`**: makes the device the root at once, without a restart: it starts again as the root, prints `TET ROLE root=1`, and answers `TET OK root 1`. A command after it goes to the root. On a former root that listens at boot it ends the listening.
- **`root 1`**: the root from the next restart, without listening at that boot. Each `root` answers with the value it was given: `TET OK root 1` or `TET OK root 0`.
- **`root 0`**: an ordinary device from the next restart.

A device that becomes the root begins its root journal anew, unless it is the root already or listens at boot ([what it keeps](devices.md#what-it-keeps)).

### `gateway <0|1|2>`

Every device type. Makes the board the radio of a root on a computer (1), such a radio that also plays as an ordinary
device (2), or an ordinary device again (0), and restarts it ([gateway mode](devices.md#gateway-mode)). The answer is
`TET OK gateway 0`, then `TET RESTARTING`. Another number is refused.

### `class [<name>]`

The class it asks for when it joins a game, from the next restart; none without a name. Forgets the class the organizer linked.

### `identifier [<name>|off]`

`rg_box` only. Sets, clears or only prints its persistent name: `TET IDENTIFIER <name>`. Up to 12 letters, digits, `-` or `_`.

### `marker [<colour> <marking>]`

Every device type. Sets or only prints the device's own [colour and marking](devices.md#colour-and-marking):
`TET MARKER <colour> <marking>`, `TET MARKER 0 0` for one never given them. Decimal: a colour up to 255, a marking up to
65535; anything else is refused. `marker 0 0` sets the defaults back.

### `label <colour> <marking>`

Labels each card read next, one marking higher each time. `label off` ends it. Decimal: a colour up to 255, a marking up to 65535; anything else is refused.

### `in <event> [<buttons>]`

Acts as if the hardware made the event. Result: 1 if the game took it.

- `semaphore`: `tap`, `light`, and its buttons' events, such as `sw1_clicked`, and `chord` with the mask of both buttons: `in chord 3`.
- `s3-root`: `tap`, `light`.
- `rg_box`: also `primary`, `secondary`, `back`, `tick`.
- `logic-v2.0`, `logic-v2.1`: their buttons' events, `left_up_pressed` to `right_enter_hold_ended`, and `left_chord` and `right_chord` with the mask of their buttons, two or more: `in left_chord 3` is up and down ([devices](devices.md#logic-v20-and-logic-v21)); not `tap` or `light`.
- `robodeck`: `boot`, its D-pad's events, `up_pressed` to `right_hold_ended`, and `chord` with the mask of its buttons, two or more: `in chord 3` is up and down ([devices](devices.md#robodeck)); not `tap` or `light`.

### `set <reading> <value>`

Sets a reading that the game can ask for: `battery` (100 at first), and on `s3-root` also `button` (0). The value is decimal. Not on `rg_box`, `logic-v2.0`, `logic-v2.1` or `robodeck`.

### `restart`

Restarts. The only answer is `TET RESTARTING`.

## Running a game

### `create <setup number>`

*Root.* Begins a new session of the setup stored under that number, paused. Result: the session's number.

### `start`, `pause`

*Root.* Starts or continues the session; pauses it. Not in provisioning.

- **`start <at>`**, **`pause <at>`**: [scheduled](sessions.md#scheduled-starts-and-pauses) for session time `<at>`, in decimal seconds (`time` in `status` is ms), later than now; **`start +<s>`**, **`pause +<s>`**: that many seconds (decimal) from now, as `start +600` for in ten minutes. Every device applies it at that time by its own clock. Result: its number in the timeline. It leaves the room that game events leave.

### `cancel <n>`

*Root.* Cancels the scheduled start or pause numbered `<n>` (hexadecimal, as `timeline` numbers it), before it takes effect. It stays in the timeline, and no longer counts. Not in provisioning. One of the [game's schedule](sessions.md#the-games-schedule) is then skipped.

### `end <n>`

*Root.* Ends the [lasting timeline event](sessions.md#lasting-events) numbered `<n>` (hexadecimal, as `timeline` numbers it) now; **`end <n> <s>`**: it lasts `<s>` seconds of game time (decimal) from its start instead, 0 as if it never lasted; **`end <n> +<s>`**: it ends `<s>` seconds later than it would. Every device ends it by its own clock at the new time. Refused for an event that does not last, has ended, or was cancelled, and in provisioning. Result: its new length, in ms. It leaves the room that game events leave.

### `schedule`

*Root.* Prints `TET STEP <n> <action> <clock> <s> <prepared> <state>` for each step of the [game's schedule](rules.md#schedule): its number; `start`, `pause`, `provision`, `provisioned` or `send`; `game`, `after` or `sinceStart`, and how many seconds; 1 if prepared; `done <time>`, `prepared <at>` or `waiting`, session times in ms as `timeline` gives them. The step's number hexadecimal, times decimal. Result: how many steps there are.

### `next`

*Root.* Does the next prepared step of the schedule now, and cancels its scheduled entry; the steps after it count from now. Result: the step's number. Not in provisioning.

### `skip <n>`

*Root.* Skips step `<n>` (hexadecimal) of the schedule: it is as done now, without doing it. Not in provisioning.

### `timeline`

*Root.* Prints `TET ENTRY <n> <kind> <time> [<at> [step <s>]|<target>] [cancelled]` for each start, pause, cancel, mark of the schedule and begin or end of provisioning: its number; `start`, `pause`, `cancel`, `done`, `provision` or `provisioned`; the session time it was pushed at, in decimal ms; for a scheduled one the time it takes effect at, and the step of the schedule it is, if any; for a cancel the number it cancels, for a mark the step done; numbers of entries and steps hexadecimal. A game event is listed only if it lasts or is prepared: `TET ENTRY <n> event <time> type <t> [at <at> step <s>] [ends <game time>]`, its type, a prepared one's time and step, and when a lasting one ends, in game time ms; an `end` as `TET ENTRY <n> end <time> <target> <length>`, the event it changes and its new length in ms. Result: how many entries the timeline has.

### `provision on|off`

*Root.* From a pause, into [provisioning](sessions.md#provisioning); out of it, back to the pause.

### `params <index>`

*Root.* A runtime param of the game, from 0, all decimal: `TET OK params <count> <name> <value> <min> <max>`, or only the count past the last.

### `param <name> <value>`

*Root.* Changes a runtime param. Decimal, also in the answer: `TET OK param <name> <value>`.

### `devices <index>`

*Root.* A device the root knows, from 0:

```
TET OK devices <count> <setup> <started> <mac> <state> <class> <type> <heard> <name>
    <map> <x> <y> <nickname> <card> <card class> <colour> <marking> <card heard> <own colour> <own marking>
```

on one line. Past the last: `TET OK devices <count> <setup> <started> 0`. `-` stands for what is unknown or empty.

- **`setup`**: the session's setup number.
- **`started`**: 1 once the session was started.
- **`state`**: `joined`, `linked` (has a class, has not joined yet), `waiting` (wants a class) or `known` (only in the root's notes).
- **`heard`**, **`card heard`**: how many ms ago.
- **`map`**, **`nickname`**: UTF-8 bytes as hexadecimal digits.
- **`own colour`**, **`own marking`**: the device's own [colour and marking](devices.md#colour-and-marking), `0 0` for the defaults.

### `classes [<type>]`

*Root.* The classes that can be linked, to a device of that type: `TET OK classes <type> <class>,<class>,...`, with `-` for none.

### `link <class> <mac>...`, `unlink <mac>...`

*Root.* Stores a class on devices, or takes it away, in the root's notes of the setup; each device near the root stores it too. Result: how many devices.

Also while the session runs or is paused. A device whose class changes starts the new class over: what it played of the old one is dropped. One without a stored class plays its row's class, else the one it declares.

### `blink <mac>...`

*Root.* The devices show themselves for some seconds. Result: how many.

## The library

### `games <index> <version>`

A game in the library, from 0: `TET OK games <version> <id> <size>`, or `<version> 0 0` past the last. The first `<version>` is `-`, then what it answered: refused if the library changed meanwhile.

### `read <id> <offset> <count>`

Bytes of an object, at most 100 (256): `TET OK read <size> <bytes>`, with `-` for none.

### `has <id>`

Result: 1 if the object is in the library.

### `drop`, `data <bytes>`, `put`

Upload an object of up to 64 KiB: `drop` clears the buffer, each `data` adds hexadecimal digits to it, `put` stores it. Result of `data`: bytes in the buffer; of `put`: the object's id. One of another [format version](storage.md#format-version) is refused and not stored: `TET ERROR put: this game needs Tet format 6; this device has format 5: reflash this device with a newer Tet`.

## Looking at a game

*Full root*, all three.

### `device <index>`

A device's state as the root knows it: `TET OK device <count> <mac> <class> <kind> <records> <heard> <broken> <values>`, or only the count and `0` past the last.

- **`class`**: its number in the game.
- **`kind`**: `root` (index 0), `member` or `guest`.
- **`records`**: how many of its records the root has; a guest's event number.
- **`heard`**: ms ago, or `-`.
- **`broken`**: 1 if the root can no longer follow it.
- **`values`**: with commas, in the order of `fields`.

### `fields <class>`

What those values are: `TET OK fields <class> <fields> <components> <list>`. Each field is `<code>.<scope>.<min>.<max>`, scope 1 local, 2 neighborhood, 3 global; then each component of a value of the game, with a partial root, `<code>.<kind>.<slot>`.

### `encounters <since>`

Up to 16 meetings numbered after `since`: `TET OK encounters <newest> <oldest> <list>`, each `<number>.<mac>.<neighbor>.<e|l|v>.<time>`: entered, left, or visited (a card). The root keeps the newest 64.

## Changing a game

`share` and `correct` first print `TET INVARIANT <text>` for each invariant the change breaks. They make it all the same.

### `share`

*Full root.* Prints `TET SHARED <value> <amount>` for each [value of the game](state.md#values-of-the-game), decimal. Result: the number of the organizer's last change.

### `share [after <number>] (set|add) <value> <amount> [(set|add) ...]`

*Full root.* Changes up to 4 values of the game at once. `<value>` is its number from `share`; both are decimal. Result: the change's number.

`after <number>` refuses it unless the last change had that number: safe to repeat.

### `conflicts`

*Full root.* Prints the [conflicts](state.md#conflicts), in the order they happened. Result: how many are undecided.

```
TET CONFLICT <mac> <time> <ago> <class> <event> <value> atLeast|atMost <bound>
    auto|high|low merge|none open|merged|unneeded <fix>
```

on one line. All but the mac is decimal.

- **`time`**, **`ago`**: when, on the session's clock, and how long ago, in ms.
- **`class`**, **`event`**, **`value`**: their numbers in the game.
- **`atLeast|atMost <bound>`**: the test that failed.
- **`auto|high|low`**: who applies its merge.
- **`merge|none`**: whether it has one.
- **`open`**: undecided; **`merged`**: the merge took its place; **`unneeded`**: merged, but the test holds again.
- **`fix`**: what `apply` would make of the values now, `<value>:<amount>,...`; `same` for no change; `-` if it cannot be applied. It depends only on what the root holds, so a restarted root shows the same (`Order::list`).

### `conflicts apply|dismiss <mac> <time>`

*Full root.* Puts the event's merge in its place, or lets the event stand, also after a merge. Result: how many are undecided.

### `correct <mac> <code>[:<slot>] <value> ...`

*Root.* Sets up to 16 values of a device. Codes and values are decimal, or a code hexadecimal with `0x`. A pair that is not two such numbers, a code or slot past 32 bits, or a code without its value refuses the whole command. Result: the correction's number.

- **Under a full root**: while paused, after the first start; with `corrections: "liveCorrections"`, at any time.
- **In provisioning**, under either root: also before the first start. `<mac>` may also be a card on a host's reader.

A partial root does not check the codes; the device skips those it does not have. It sends a device's corrections of one phase together, so together they set at most 16 values: one more is refused ([provisioning](sessions.md#provisioning)).

NOTE: `fields` prints codes in hexadecimal without `0x`. A value that is no number, and all after it, is ignored.

### `corrections`

*Root.* Prints `TET CORRECTION <number> <mac> pending|delivered|undelivered|sent` for each, the number decimal. Result: how many. `pending`: still sent, in its phase or live. `delivered`: the device's record of it came back, or a host said that it wrote it to a card. `undelivered`: its phase ended first; under a full root it may still turn `delivered`, when the device's record of it, applied in its phase, comes late. `sent`: under a partial root, whose devices do not say what arrived, its phase ended while it was sent, folded with the device's later corrections of that phase.

## For tests

- **`isolate <0|1>`**: 1 turns the radio off; 0, or a restart, on.
- **`hear [<mac>...]`**: hears only these devices, until a restart. Alone: everyone. Kept in RAM only.
- **`loss <percent>`**: loses this many of the packets it hears, until a restart. NOTE: hexadecimal, `32` is half.
- **`crash`**: aborts.

## Erasing

- **`wipe`**: erases the session, both journals and the library, and restarts.
- **`wipelib`**: erases the library, and restarts. A root keeps its session: until that session's setup and game are stored again, its `problem` says `waiting for setup <n>` or `waiting for game <id>`, it answers no join, and `devices`, `classes` and `link` answer which of them the library lacks.

Both keep whether it is the root, its class, name and failure log.

## The gateway

A board in [gateway mode](devices.md#gateway-mode) carries the messages of a root on a computer, over the same serial line
as the console's own lines (`include/bricks/tet/radio/gateway.hpp`). A message is a line, its bytes in base64; little
endian inside.

- **`tx <base64>`**: from the computer, a message to send: kind (0 to the neighbors, 1 flooded, 2 to the root), TTL,
  the count of targets (0 for everyone, up to 15) and each target (6 bytes), priority, then the payload. Answer: `TET OK tx <free>`, how many more messages
  the board can hold; or `TET ERROR tx: not a message`.
- **`hb`**: from the computer, every half second. Answer:
  `TET OK hb <mac> <type> <ms> <free> <frames> <bytes> <dropped> <mode>`: the board's own MAC and device type, its clock,
  room for messages, the frames and bytes its radio heard so far, the messages it dropped because the computer sent more
  than it had room for, and 1 for a gateway, 2 for one that also plays. The root's identity is the MAC with the bit `02` of
  its first byte flipped.
- **`TET RX <base64>`**: from the board, by itself, a message its mesh delivered: sender (6 bytes), its boot (2), number
  (4), the count of targets and each target (6 bytes), kind, TTL left, priority, 1 and the strength in dBm when it was
  heard straight from its sender (else 0 and 0), then the payload. Only while the computer spoke in the last 2 s, and only
  messages for everyone or naming the root among their targets. A gateway that plays also writes one for each such
  message of its own device, from its MAC, boot 0, with its TTL as sent and -20 dBm; the root's messages reach that
  device only if they are for everyone or name it.

In gateway mode, `status` prints `TET STATUS mac=<mac> root=0 gateway=1 format=<n> computer=<0|1> received=<n> free=<n> dropped=<n>
uptime=<ms> radio=<dBm> hear=<...> loss=<n> heap=<bytes> reset=<n>`; other commands but `gateway`, `restart`, `isolate`,
`hear` and `loss` are refused.

A gateway that plays (`gateway 2`) answers every command as an ordinary device, but `root`, which it refuses; its
`status` adds `gateway=2 computer=<0|1> free=<n> dropped=<n>` before `problem=`.

## A root on a computer

The admin service that runs the root itself ([on a computer](full-root.md#on-a-computer)) answers the same commands as an
`s3-root`, in its own process, with these differences:

- `status` has the root's fields, `clock` and `time` among them, and `computer=1 link=up|down plays=0|1`: whether the
  board answers, and whether it also plays. `mac` is the root's own, derived from the board's. While it does not, the warning
  says that the radio is unplugged. Before a board was its radio once, every command is refused.
- `in <event>` runs an event of the root's class by its name; `peers` lists who the board heard.
- `root`, `class`, `wipe`, `wipelib`, `restart`, `isolate`, `hear`, `loss`, `set` and `label` are refused: the root's
  files are in the workspace's `full-root/`, and the radio's test aids are the board's.

## Lines a device prints by itself

- **`TET READY <mac> root=<0|1> reset=<n> radio=<dBm>`**: booted; `s3-root` adds `psram=<bytes>`. `root=0` also while a former root listens. A gateway prints
  `root=0 gateway=1`.
- **`TET ROLE root=<0|1>`**: it became the root, by `root 1 now`, its buttons or listening at boot; or, `root=0`, a former root heard another root and stays an ordinary device ([falling back](devices.md#falling-back)).
- **`TET LASTFAIL <error> session=<session> uptime=<ms> <reason>`**: at boot: the last failure logged.
- **`TET OUTPUT <ms> <text>`**: not on `rg_box`: the text the game's render set with `text` ([screens](screens.md#what-a-device-can-do)), when it changed; `null` without a game.
- **`TET ERROR <Name>`**: a hard error stopped the game.
- **`TET WARNING <text>`**: a new warning, the game goes on ([troubleshooting](troubleshooting.md#a-warning)); empty when it is over.
- **`TET FAIL <reason>`**: an unexpected error reached the main loop; the game stops with the hard error `Internal` (`Memory` for a failed allocation) until a new session ([recovery](devices.md#recovery)).
- **`TET NVS <error>: erased`**: at boot, NVS could not be read and was erased: whether it is the root, its class, its name, and its colour and marking are gone.
- **`TET BLINK`**: the organizer asked it to show itself. Not on `rg_box`.

## If the device does not boot

- **`TET FAIL boot: <reason>`**, every second: only these commands work, and only with a plain newline, no carriage return:
  - **`wipe`**, **`restart`**: as above.
  - **`clearlegacy`**: erases the session of an older firmware and keeps the library. Not on a root.
  - **`identifier off`**: `rg_box` only.

## See

- [Troubleshooting](troubleshooting.md): hard errors and warnings.
- [Admin page](admin.md): running a game.
