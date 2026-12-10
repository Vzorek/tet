# Tet

A framework for running partially distributed outdoor games on potentially
constrained embedded devices with some networking ability. This glossary is the
language of the games and their runs; the code uses the same terms. A defined term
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
- a render function, which takes the _device state_ and uses the hardware's inputs
  and outputs to present it to the _players_;
- an event translation function, which takes events produced by the hardware (an
  identifier and arguments) and returns the corresponding events of the _game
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
_host_ it is visiting.

**Neighborhood**:
The set of _devices_ one _hop_ from a given device. A _guest_'s neighborhood during a
_visit_ is its _host_ alone; a host's neighborhood includes the guests visiting it.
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
either settles on both sides or, when they part midway, ends in the failure mode its
_designer_ declared for it: loss (what was moved may vanish) or doubling (it may
exist on both sides), never the other. The word is for exchanges between neighbors only:
a _device_'s exchanges with the _root_ (requests, uploads, publications, _corrections_) are
not transactions.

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

## Game runtime

**Game definition**:
The abstract definition of a game, independent of any _devices_: its _device
classes_, their _device adapters_ and its _environmental state_.

**Game**:
Short for _game definition_.

**Device class**:
A role in a _game_, such as `truck` or `box`, with its own _device state_ and events.
_Avoid_: class (alone), role

**Callback**:
A JS function a _game definition_ gives as an event's action or guard, in place of the DSL's
predicates and actions. Every device runs it alike, and the build does not verify it
([callback handlers](docs/callback-handlers.md)).
_Avoid_: handler (alone), which also names the generated logic's one entry point

**Device state**:
The in-game state of one _device_, as its _device class_ defines it: what its events
change and its _device adapter_ renders. Its fields are local, neighborhood (advertised
to its _neighborhood_) or global (published by the _root_), and every one has exactly
one writer, the device itself; other devices only read them, and a change across
devices is a _transaction_.
_Avoid_: in-game state, shared state, shared field

**Environmental state**:
State of a _game_ that is no single _device_'s own: values several devices contribute
to or read. The only state with many contributors: each writes its own component, and
the components merge monotonically, so they never conflict.
_Avoid_: shared state

**Setup**:
A _game_, its game-wide values and its rows. A row matches _devices_ by MAC or
persistent name, or cards by UID, colour or marking, and gives them setup values and,
optionally for a _device_, a _device class_; a _device_ whose row names none plays the
class it declares when it joins a _run_.
_Avoid_: lineup, plan

**Session**:
One playthrough of a _setup_.

**Run**:
One loading of a _session_ on the _devices_. Devices that restart during it come back
to the same run.

**Timeline**:
The one ordered list of what the _root_ pushed in a _run_: its starts and pauses and the
_game_'s own _timeline events_. Every _device_ holds it and applies it in order.
_Avoid_: notification list, notice feed

**Timeline entry**:
One entry of the _timeline_: a start, a pause or a _timeline event_.

**Timeline event**:
What the _game_'s _root_ pushes into the _timeline_ for every _device_ to react to, with
its arguments. A full _timeline_ refuses it and the _game_ goes on.
_Avoid_: notification, notice

**Root**:
The one _device_ of a _run_ that referees it: it controls the run and keeps what the
_game_ must agree on. It implements an implicit root _device class_. _Partial root_ and
_full root_ are its two kinds. Both have the same _device state_ and _environmental
state_; they differ only in what the root adds.

**Partial root**:
A _root_ that answers _devices_' requests; devices act alone and send it requests. It
keeps only its own _device state_, which it publishes, and the _environmental state_ every
device joins, and no view of other devices.
Only a game with a partial root has requests.
Say "a game with a partial root".
_Avoid_: mini root, mini game

**Full root**:
A _root_ that archives and orders every _device_'s history, keeps an _actual view_ and a
_should view_ of each device's state and publishes their global fields from the actual
view. Each device is the only writer of its own state, so the root never acts on its
judgment: the should view only advises. It also checks the _game invariants_ and sends the
_organizer_'s _corrections_. A game with a full root has no requests
([commitment engine](docs/commitment-engine.md)).
Say "a game with a full root".
_Avoid_: full game

**Actual view**:
A _full root_'s copy of one _device_'s state as the device holds it, rebuilt from the
device's records in its order. It is what the root publishes.

**Should view**:
A _full root_'s copy of one _device_'s state as the game should look in the root's commit
order: each of the device's events judged again, with its global reads and environment
counters answered by the committed values, and left out where its guard no longer holds or
where the device made it in a pause it had not heard of, by the session clock its record
holds. Neighborhood reads and transaction legs stay as the device recorded them. Advice
only: nothing is dropped or adopted from it
([commitment engine](docs/commitment-engine.md#the-two-views)).
_Avoid_: committed view (for this)

**Correction**:
The _organizer_'s change to one _device_'s state, sent by a _full root_: the only way
anything but the device's own events changes its state. The organizer picks its kind: a
compare-and-set keyed on the device's journal position (the default, so a field the device
wrote since is skipped), a delta, a force set, or a corrective action the _designer_
declared for the _device class_, which sees the relationships between its fields. The
organizer's runtime policy (`auto`, `atPause`, `manual`) decides when the root releases
it. Being built ([commitment engine](docs/commitment-engine.md)); today it is a pause
correction, sent and applied only while the _run_ is paused.
_Avoid_: reconciliation (for this), pause correction

**Drift**:
Where a _device_'s _should view_ differs from its _actual view_, per field: how far the
conflicts the device could not see have taken it from what the game should look like. The
_organizer_ (or, proposed, a game predicate) decides whether it is large enough to correct.

**Game invariant**:
A named condition on _device state_ the _designer_ declares, checked by the _root_; a
violation is a warning to the _organizer_, never a refusal, and the organizer decides
whether a _correction_ is due.
_Avoid_: assertion, constraint

**Neighborhood interaction**:
An event of one _device_ that reads or changes state shared with its _neighborhood_,
such as a _station device_ scoring when a carrier is near, or a truck visiting a box.

**Owner**:
Ambiguous: in the docs both the project's owner and a _device_'s numeric identity in
a _run_. Say **owner id** for a full root's run-local history number (the root 1, a
resident its position among the run's members plus two), and **device id** for a _device_'s 6-byte id (a
resident's MAC), which frames, records and the root's tables carry.
