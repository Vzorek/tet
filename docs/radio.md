# Radio

Every message that devices send each other. They use ESP-NOW, on one channel, without encryption, and the mesh of bricks' `disnet` (`mesh.hpp`). A message is at most 1447 bytes, and all are sent to everyone in reach; all but those to neighbors are passed on by whoever hears them.

The mesh does the addressing; messages carry content. Its header names who sent a message (its *origin*) and, for a message for some devices only, which (its *targets*, up to 15); a device hands a message with targets to its game only if it is one of them (`Node::receive`). So no message below names its sender, and offers and answers do not name whom they are for: an offer goes to its responder alone, and one answer message answers up to 15 neighbors, each answer naming its initiator by its place among the targets (one byte, not six). Ids that are content stay in the messages: the device whose events an uplink carries, as one device carries another's to the root (`bayou/relay.hpp`); the devices an acknowledgement covers, which relays overhear and keep for the devices they carry for, so they are not its targets; the writers of LVar entries; a card's id. Each target after the first takes six of a message's bytes. This saves six bytes on every state message and join, eight on every advert, twelve on every offer, and on every answer message six for the sender and five for each answer, less six for each initiator after the first. A device that is not an offer's or answer's target no longer hears it at all: nothing took anything from overhearing them.

Numbers are little endian. The tables say what is in a message; the bytes are in `radio/frames.hpp`, `partial/frames.hpp`, `shared/gossip.hpp`, `session_control.hpp` and `linking.hpp`.

## Who sends when

A device sends at most four messages a second (`airtime.hpp`), where a long one counts as one for each 250 bytes, and those it passes on do not count. The root's pieces of games and setups count as one each, however long, at an ordinary device's rate: at most four a second, also when the root's rate has grown (`AirtimeConfig::flat_transfer`). This flat rate is the root's alone: `Node` sets it only when made as the root, and a device that changes its role gets a new `Node`. Only the root serves games and setups (`Replicator` answers a request for pieces only on the root), so at most one device sends pieces at this rate, four messages of 1447 bytes a second, about 5 % of the air at 1 Mbit/s. Paid by bytes, a piece took six of the root's four tokens a second, behind its register and acknowledgements, and a device linked as soon as it showed up waited seconds for the rest of the game before it played. Other devices' adverts and requests for pieces, and the root's other messages, still count by bytes. The root answers everyone, so it sends one more a second for every 8 devices it admitted, up to 16 at 96 devices (`Airtime::serve`). Sixteen is four devices' worth, and sixteen messages of 250 bytes take about 4 % of the air: at 100 devices the root's acknowledgements and answers each name many devices, so more messages would add air but little news. What matters most goes first:

1. the root's commands
2. the root's acknowledgements
3. the register
4. values of the game
5. events and requests for the root, and joins
6. transactions
7. neighborhood values, and what is carried for others
8. corrections
9. games

Games get at least one message in four.

A device passes on others' messages by the same order, then first come first served, at most 2000 bytes a second, and drops one it could not pass on within 2 s (`mesh.hpp` in bricks' `disnet`). When it holds too many, it drops the least important. It never drops its own: one that does not fit pushes out a less important message of others, or waits until there is room. It passes on the first copy of a message it hears, or a later one if no copy went on before. It remembers a message for 4 s.

Each pass of the firmware's loop, every 20 ms, reads every message heard since the last (`radio/firmware_mesh.hpp`).

## How far

A message goes to the neighbors, to everyone (*flooded*), or toward the root, which travels as a flooded one but never with a TTL below 2. Only those in reach hear a message to the neighbors, and nobody passes it on. The others travel so many hops as their number, the *TTL*, says: with 2 the neighbors' neighbors hear them too. While a game is on the TTL starts at 10. Otherwise it is 3. It grows by 2, up to 16, when messages do not arrive while the channel is quiet, and falls by 1 each minute, never below 2 nor above 63 (`radio/flood_ttl.hpp`). The channel is quiet while the frames a device's radio heard in the last 4 s, every copy counted, took less than 15 % of the air: in a busier one messages are lost to collisions, and a longer reach would only add to them. `ttl=` in `status` shows it.

## Games and sessions

| Message | Contains | Sent |
| --- | --- | --- |
| `'A'` offer | version, device type, whether it is a root, name, colour and marking | to neighbors, every 2 s |
| `'W'` want | what it wants, which pieces are missing | to the root, as a neighbor |
| `'K'` piece | of what, its size, the number, the bytes | by the root, to neighbors, when asked |
| `'R'` register | see [sessions](sessions.md#the-register) | flooded by the root at a command; to neighbors for 10 s after a new command, and to a neighbor that is behind |
| `'r'` summary | the register's counter, session and root, the sender's clock, the latest clock it knows of, how many devices from the root's clock it is | to neighbors, 0.1 to 2 s apart (Trickle), once the register is 10 s old; to ask a neighbor that is ahead |
| `0xc3` join | session, class, setup row, whether a class is stored on it, whether it started over, device type, name, colour and marking | to the root |
| `0xcb` link | session, what, then for a class, none or blink the device's id (and the class); for joined each device's id, class and owner number, up to 130 | joined: flooded by the root, gathered for half a second; the rest to neighbors |
| `0xcc` card | session, the card's id, class and label, the last correction written to it | to the root, by its host: once a card has lain on its reader for 2 s, then each minute while it stays; twice, 10 s apart, once it is gone |

Only the root gives out games and setups, to devices that hear it straight (`replicator.hpp`). Devices pass none on. A setup is fetched again when its hash is not the register's.

## Play

| Message | Contains | Sent |
| --- | --- | --- |
| `0xc0` state | session, the sender's class, the game's values, the sender's neighborhood values | to neighbors, as often as the game says and when a value changes |
| `0xc1` events | session, id, owner number, number of the first, then each with its length | to the root |
| `0xc2` acknowledgement | session, then for up to 90 devices the id, owner number and last event that the root has | flooded by the root |
| `0xc5` offer | session, the sender's class, kind of transaction, its number, when it ends, data, then the offer's entries | to its responder, a neighbor |
| `0xc6` answer | session, and for each: to which of the targets, its number, yes with the answer's entries, no, finished, settled, declined or abandoned | to the neighbors answered, up to 15 |

## With a full root

| Message | Contains | Sent |
| --- | --- | --- |
| `0xbc` published | session, then each owner's global values with its class | to neighbors |
| `0xc7` correction | session, device or card, number, phase (none for a live one), the event of a merge, then values or the merge's time and recorded values | flooded by the root, in its phase; a live one at any time |
| `0xc8` writes | session, then each change of a value of the game or of a device's own values that `all` reads | flooded once, then to neighbors who lack it |
| `0xc9` answer | one page of it: session, its number, page and count of pages, a hash of the whole answer, the values of the game on the first page, and which changes of each device are in them, with the device's values that `all` reads, on as many pages as they need | flooded by the root, then to neighbors |
| `0xca` digest | session, the last answer it has, the last change of each device, as many as one frame holds, the rest in later digests | to neighbors |

## Getting to the root

A device numbers its events and sends those the root has not acknowledged: at once, after 1 second, after 2, 4, and then every 8 (`radio/uplink.hpp`). It never gives up. In a running game with shared values they give way to those: a frame waits up to a minute to fill, one not acknowledged is sent again after 5 seconds, then ever more rarely, up to every 5 minutes, and after an acknowledgement the next frame waits 10 times as long as the acknowledgement took to come, at most 5 minutes, and at least 15 seconds or, if shorter, as long as that frame waited for it.

Under a partial root, a device's requests that the root has not acknowledged are at most 64: then the device refuses events that would send more ([`game.request`](rules.md#gamerequestname---)).

With a full root, a device that does not hear the root streams its own events: a frame each second, each going on after the last event it sent, back to the oldest after the newest, so that a device passing by carries the whole backlog (`Uplink::stream`). It also keeps other devices' events, and passes them on when it hears the root again (`bayou/relay.hpp`), and the root's acknowledgements to those devices. It keeps them in a ring of 4 KB of RAM, where a new one pushes out those worth least, of equal ones the oldest, and none older than ten minutes; the root's acknowledgements only for the last 16 devices it carried for (`Relay::ring_bytes`, `Relay::max_clients`). That is a few dozen frames, not ten minutes of a crowd's events. It keeps them by each device's id and owner number, and drops them once the root's acknowledgement for that number covers them.

## Neighbors

A message heard straight from its sender has a strength, in dBm. A device's neighbors are those it heard lately; one is `touch` or `near` by how strong it is heard (`partial/neighborhood.hpp`). The numbers come from the game: see [distance](rules.md#distance).

## Measured

On Schwi's ns-3 ESP-NOW radio, 100 devices in a 10 m square, flag race for 120 s, seeds 1 to 3 (`flag_race_schwi_tests <dir> crowd --ns3 100`). Each device runs as its firmware does: each 20 ms pass polls the mesh once, then the node, and frames heard in between wait in the firmware's radio queue (`Cadence::Firmware`, `radio/firmware_mesh.hpp`). *Air* is the airtime of every frame sent, over the run's length; above 100 % frames overlap and collide. The times are until every device shows the value, median / 90th percentile / largest, in seconds.

| Mesh and radio | air | frames/s per device | heard by | shared value | award | radio queue overflow |
| --- | --- | --- | --- | --- | --- | --- |
| bricks c15fb401: a ring of 64 duplicate records; 8 frames read per pass; Tet's radio without the rules above | 109–321 % | 9.0–33.8 | 13–30 % | 0.18–1.39 / 0.72–2.77 / 1.43–5.74 | 0.34–2.04 / 1.19–2.79 / 1.48–4.42 | 0.7–1.5 million |
| bricks 38d2f50f: duplicate records by time; 8 frames read per pass; Tet's radio without the rules above | 113–119 % | 9.5–10.2 | 27–29 % | 0.21–0.23 / 0.74–0.83 / 1.62–1.81 | 0.24–0.48 / 0.56–1.03 / 1.43–1.55 | 0.72–0.74 million |
| bricks 38d2f50f, the whole queue read each pass, the rules above | 57–58 % | 2.9 | 48–51 % | 0.10–0.12 / 0.58–0.60 / 1.37–1.63 | 0.06–0.08 / 0.08–0.14 / 0.10–0.28 | 0–38 |

Every score, claim and award arrived in every run. The busiest second still takes 123–126 % of the air.

The clock, 11 devices on a line on Schwi's radio, the far half away for 1, 5 or 15 minutes (`flag_race_schwi_tests <dir> clock`): 10 s after the far half comes back, the largest difference from the root's clock is 14–50 ms, against 19–57 ms when devices took the clock only at a command. After a pause and a start it is 20 ms.

## See

- [Timelines](timelines.md): how messages get from device to device, in pictures.
- [Architecture](architecture.md): what the messages are for.
- [Full root](full-root.md): values of the game.
- [Console](console.md): `peers` and `status` show what is heard.
