# Tet

A framework for running partially distributed outdoor games on potentially
constrained embedded devices with some networking ability. This glossary is the
language of the games and their sessions; the code uses the same terms. A defined term
is in _emphasis_ where another definition uses it.

## People

**Designer**:
The person who creates the _game definition_.
_Avoid_: user

**Organizer**:
The person who runs a _game_: makes the _setup_ and starts its _sessions_. The
_designer_ and the organizer may be the same person or two.
_Avoid_: user, admin

**Player**:
A person playing the _game_ using the _devices_.
_Avoid_: player (alone) for a device

## Devices

**Device type**:
A group of physical devices sharing the same design of electronics and mechanical
form.
_Avoid_: hardware type

**Device**:
A single unique participant in a _run_, implementing at most one _device class_ on a
physical device of some _device type_, using a _device adapter_. It has its own
_device state_, events and identity. _Residents_ and _guests_ are both devices.
_Avoid_: node

**Physical state**:
The current state of a _device_'s own hardware, such as a button held down or a
sensor's reading, as its _device adapter_ reports it. Events may read it, and what
they read is recorded with them; the game never writes it, and it holds nothing of the
game's.
_Avoid_: hardware state, device state (that is the in-game state)

**Device adapter**:
A designer-provided set of functions for one _device class_ on one _device type_:
- a render function, which reads the _device state_ and calls the device type's render
  API to present it to the _players_, keeping values of its own between frames in its
  context;
- an event translation function, which takes events produced by the hardware (an
  identifier and its parameters) and returns the corresponding events of the _game
  definition_.
- a poll function, which returns the device's current _physical state_ when an event
  asks for it.
_Avoid_: adapter (alone)

**Player device**:
A _device_ tied to one _player_. A _game_ may have none.

**Station device**:
A _device_ that stays in one physical spot during a _game_.

**Token device**:
A movable _device_ tied to no _player_; likely in _games_ without _player devices_.
_Avoid_: item

## Network

**Network**:
An abstract mesh network of _devices_, not necessarily built on a single network
technology.

**Resident**:
A _device_ with its own radio: it can reach other residents, and the _root_, itself.
A resident can also be a _host_.
_Avoid_: board, node

**Guest**:
A _device_ that cannot reach other devices itself: it acts only during a _visit_ to a
_host_, which does its reading and writing. Otherwise it behaves like any other
device. A _card_ is the first kind; there may be others.
_Avoid_: proxied device, proxy, card or tag (for the general concept)

**Host**:
A _resident_ that _guests_ visit: it reads and writes the guest and runs its events
for it.
_Avoid_: ProxyHost, proxy, relay, reader (for the general concept)

**Visit**:
One _guest_ at one _host_, from the moment the host can read it until it is gone: the
guest's events run on the host, and its new _device state_ is written back.
_Avoid_: tap, contact, session

**Card**:
A _guest_ whose _device state_ lives on an NFC tag; its _host_ is a card reader, and a
_visit_ is the card held to the reader. Its _device type_ is the tag's model.

**Hop**:
One edge of the _network_: two _residents_ within radio reach, or a _guest_ and the
_host_ it is visiting. Each has a cost, which exists only to define the _neighborhood_:

| Cost | Between | Networks |
| --- | --- | --- |
| 0 | parts of one device | USB |
| 1 | devices close in the world | ESP-NOW, Bluetooth, NFC |
| 2 | devices anywhere | Ethernet, the internet |

**Neighborhood**:
The set of _devices_ that a given device reaches at a cost of at most 1 in all. A
_guest_'s neighborhood during a _visit_ is its _host_ alone; a host's neighborhood
includes the guests visiting it.
_Avoid_: nearby, in range

**Neighbor**:
A _device_ in another device's _neighborhood_.

**Advertisement**:
A _resident_'s periodic broadcast of itself and its neighborhood-visible state to
whoever is in reach; it is how residents learn their _neighbors_.
_Avoid_: beacon (in prose)

**Entering and leaving**:
A _device_ enters another's _neighborhood_ when it is first heard there, or when its
_visit_ begins; it leaves when it is no longer heard, or when the visit ends. Both
are events the _game_ can react to.

**Transaction**:
An explicit exchange between two _neighbors_ that changes the state of both. It
either settles on both sides or, when they part midway, ends on a side that cannot tell how
it ended as its _designer_ declared: as if it failed (`assumeFailed`) or as if it succeeded
(`assumeSucceeded`), all of that side's part or none. The other side may have ended the other way,
so what was moved may vanish or exist on both sides in either mode. The word is for exchanges between neighbors only:
a _device_'s exchanges with the _root_ (requests, uploads, publications, _corrections_) are
not transactions. A transaction that is refused or declined did not happen: neither side
changes or records anything.

**Offer**, **answer** (of a _transaction_):
Its two messages. The initiator sends the offer, the responder the answer with its accept;
each half reads only the other side's message, never the other's fields. An entry passes a
field of the sender on, or is a value made from the sender's state.

**Decline**:
The initiator's end of a _transaction_ whose request fails on the answer, or cannot pay what
the answer asks: as if it had not happened. Unlike a refusal, which the responder gives.

**Escrow**:
One side's open part in a _transaction_ until the other side confirms: a reservation in
its own state, not a removal. The units it will give stay in their fields, reserved, and
the initiator reserves room for the units it will receive. Its own rules still see the
whole value but may not spend reserved units or fill reserved room; settling takes the
units out, and a refund only drops the reservation.

**Relaying**:
Passing other _devices_' messages on toward the _root_ and back: at once to whoever is
in reach, or later, by holding them until the root or the device comes into reach.
Every _resident_ relays; a _guest_ does not. It is something residents do, not a kind
of resident.
_Avoid_: relay (as a noun for a device), host, proxy

**Repeater**:
A _resident_ with no _device class_: it only relays.

**Gateway**:
A board at the USB of a computer that runs the _root_ itself: it carries the root's messages between the computer and
the air. To other devices the root is a station of its own, under an identity derived from the board's MAC. A gateway
plays no _device class_, unless it is a gateway that also plays: then it is also an ordinary _resident_ under its own
MAC, and talks to the root over the USB. Every device type can be one.
_Avoid_: bridge, host, relay, dongle

## Game runtime

**Game definition**:
The abstract definition of a game, independent of any _devices_: its _device
classes_, their _device adapters_, its _values_ and its own rules.

**Game**:
Short for _game definition_.

**Device class**:
A role in a _game_, such as `truck` or `box`, with its own _device state_ and events.
The game's own rules are a class too, `game`, which the _root_ plays: with inputs, timers,
ticks and a screen, but no neighbors. A game may have no other class.
_Avoid_: class (alone), role

**Callback**:
A JS function a _game definition_ gives as an event's action or guard, in place of the DSL's
predicates and actions. Every device runs it alike, and the build does not verify it
([screens](docs/screens.md)).
_Avoid_: handler (alone), which also names the generated logic's one entry point

**Device state**:
The in-game state of one _device_, as its _device class_ defines it: what its events
change and its _device adapter_ renders. Its fields are local, neighborhood (advertised
to its _neighborhood_) or global (published by the _root_), and every one has exactly
one writer, the device itself; other devices only read them, and a change across
devices is a _transaction_.
_Avoid_: in-game state, shared state, shared field

**Value of the game**:
A value every _device_ can change and all read; the _game_ has one of each, as against
_device state_. Its type says how changes combine: added up, the latest, or both. The build
keeps one as an LVar when the rules only raise it and test it with `atLeast`: the changes never
conflict, under either kind of _root_. Any other use makes it a shared value, whose changes a
_full root_ orders by when they happened
([how a value is kept](docs/state.md#how-a-value-is-kept)).
_Avoid_: shared value, shared state, environmental state, global variable

**Count of devices**:
What `<class>.all` works out over the _devices_ of a class that have been heard of: how many
pass a test of their global numbers, or the sum, largest or smallest of one. Each such device
writes those numbers as a _value of the game_ is changed; with a _full root_
([other devices](docs/state.md#other-devices)).
_Avoid_: aggregate (which is of a _neighborhood_), census

**Entry**:
One set of fields of a `keyed` or `indexed` _value of the game_: one per name, as a team's
points, or per index ([entries](docs/state.md#entries)).
_Avoid_: slot, key value, KeyedCounter

**Conflict**:
An event whose tests of the _values of the game_ or of _counts of devices_ turn out not to have
held, once the _root_ knows everything that happened before. Its merge takes its place, or the
_organizer_ decides.

**Setup**:
A preset of a _game_ under a number the _organizer_ chooses: its game-wide values, its lists of
names and its rows. It is written in a setup file beside the game, as calls that link each class to devices or cards,
which the build checks, and the _organizer_ may change it on the admin page. A row matches _devices_ by MAC, persistent
name, or their own colour or marking, or cards by UID, colour or marking, and gives them setup values and, optionally
for a _device_, a _device class_; or it offers a class for the _organizer_ to link by hand. A
_device_ plays the class the _organizer_ stored on it, else its row's, else the one it declares.
_Avoid_: lineup, plan

**Session**:
One playthrough of a _setup_ on one _root_. Starting again is a new session; an old one is
never loaded again. Devices that restart during it come back to the same session.
_Avoid_: run

**Provisioning**:
A kind of pause in which the _organizer_ prepares the _game_: no rules run, values of _devices_
and _cards_ are set freely, and devices show another screen. It begins from a pause and ends in
it ([sessions](docs/sessions.md#provisioning)). Not the same as `provisions`, the class a host
gives to unknown cards.

**Timeline**:
The one ordered list of what the _root_ pushed in a _session_: its starts and pauses, the begins
and ends of _provisioning_, and the _game_'s own _timeline events_. Every _device_ holds it and applies it in order.
_Avoid_: notification list, notice feed

**Timeline entry**:
One entry of the _timeline_: a start, a pause, a begin or end of _provisioning_, or a _timeline event_.

**Timeline event**:
What the _game_'s _root_ pushes into the _timeline_ for every _device_ to react to, with
its arguments. A full _timeline_ refuses it and the _game_ goes on.
_Avoid_: notification, notice

**Timeline event request**:
A _device_ asking the _root_ for a _timeline event_, under either kind of root. The root
decides by the rules of the _game_ whether it happens, as requests arrive. "Request" for short.
_Avoid_: notification request

**Root**:
The one _device_ of a _session_ that referees it: it controls the session and keeps what the
_game_ must agree on. It plays the _device class_ `game`. _Partial root_ and
_full root_ are its two kinds.

**Partial root**:
A _full root_ with features turned off: it answers _timeline event requests_; devices
otherwise act alone. It keeps only its own _device state_ and the _values of the game_, and
no view of other devices. The _game_ declares it; nothing switches the kind of root by itself.
Say "a game with a partial root".
_Avoid_: mini root, mini game

**Full root**:
A _root_ that archives and orders every _device_'s history, keeps an _actual view_ of
each device's state and publishes their global fields from it. Each device is the only
writer of its own state, unless the game has _live corrections_. It also checks the _game invariants_ and sends the
_organizer_'s _corrections_, and answers _timeline event requests_
([full root](docs/full-root.md)). The default kind.
Say "a game with a full root".
_Avoid_: full game

**Actual view**:
A _full root_'s copy of one _device_'s state as the device holds it, rebuilt from the
device's records in its order. It is what the root publishes.

**Correction**:
A change to a _device_'s own state that does not come from the device's own events. Only
a _full root_ sends corrections while the game is played or paused; in provisioning a _partial root_ sets values
too ([sessions](docs/sessions.md#provisioning)). The _designer_ chooses between two kinds of game:

- **Paused corrections only**: the _organizer_ makes every correction, and it is sent and
  applied only while the _run_ is paused ([full root](docs/full-root.md#corrections)). The
  default: `corrections: "pausedCorrectionsOnly"` in the code.
- **Live corrections**: corrections at any time, and a merge that takes the place of an
  event that turns out not to have been possible may change the device's own state: the
  root sends it to the device, which runs it. The same _full root_ plays both kinds
  ([full root](docs/full-root.md#live-corrections)). `corrections: "liveCorrections"` in the code.

_Avoid_: reconciliation, remote reconciliation, "always", "never"

**Game invariant**:
A named condition on _device state_ the _designer_ declares, checked by the _root_; a
violation is a warning to the _organizer_, never a refusal, and the organizer decides
whether a _correction_ is due.
_Avoid_: assertion, constraint

**Neighborhood interaction**:
An event of one _device_ that reads or changes state shared with its _neighborhood_,
such as a _station device_ scoring when a carrier is near, or a truck visiting a box.

**Owner**:
A _device_'s numeric identity in
a _session_. Say **owner id** for a full root's session-local number of a device (the root 1, a
resident the place of its admission plus two, which the root tells it when it joins), which keys its published values, and **device id** for a _device_'s 6-byte id (a
resident's MAC), which frames, records and the root's tables carry.
