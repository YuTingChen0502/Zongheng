# Zongheng: Design Specification

**English** · [中文](#縱橫設計規格)

This document specifies the game rules, parameters and network architecture of Zongheng. It is the
single reference for the implementation: rules are numbered `R<group>.<item>` and architecture
sections `5.x`, and the source code cites both. Terms are defined only in the glossary (§2) and
numeric values only in the parameter tables (§4); rules refer to parameters in braces, e.g.
{march time}.

Contents: [1 Overview](#1-overview) · [2 Glossary](#2-glossary) · [3 Rules](#3-rules) ·
[4 Parameters](#4-parameters) · [5 Architecture](#5-architecture) ·
[6 Implementation status](#6-implementation-status) · [7 Design decisions](#7-design-decisions) ·
[8 References](#8-references)

---

## 1. Overview

**In one sentence.** Cooperation is the only way for the weak to beat the strong, yet only one
player can win; in a world you cannot fully see, you must judge when the ally beside you will
turn.

**In one minute.** The map is a network of castles joined by roads. Each player starts with one
capital; the other castles are held by neutral garrisons. Destroy a castle's defenders and you take
it at once, together with an intel card. Every castle you own scores points each second and trains
units on its own. You may ally with other players to attack together, but an ally can defect at any
moment and open fire, at the price of earning no merit and being revealed to all. The map is
covered by fog of war; secret lines and intel cards are how you find out who is lying. In the
endgame all scoring is doubled. The highest score when time runs out, or the last player standing,
wins.

**Design pillars** (every rule must serve at least one):

1. *Cooperation beats strength.* Allies combine their units to take strongholds or strong
   opponents, and the merit formula rewards fighting against the odds.
2. *Betrayal is about timing.* Agreements are not enforced; defecting opens fire immediately but
   costs merit and exposure, and the endgame pushes alliances to break.
3. *An unclear picture.* Fog of war leaves room for lies, which gives intel cards and secret lines
   their value.

**Constraints.** A match fits within {match length}; the rules can be explained in a minute;
everyone always has something to do, with no waiting for turns; the screen stays simple, and every
reward flows from capturing castles.

**Core loop.** Send units to capture neutral or enemy castles → grow score, unit production and an
intel hand → find allies when your forces are not enough → judge whether they can be trusted →
cooperate or defect.

**Pacing**

| Phase | Time | What players do |
|---|---|---|
| Opening | first ~1.5 minutes | leave the capital, ally or go alone against neutral garrisons, collect the first intel cards |
| Midgame | until the endgame | expand castles and production, probe with secret lines and intel, target the leader |
| Endgame | the last {endgame length} | scoring doubles; only one can win, so alliances break and decisive battles begin |

**Highlight moments** (shown prominently on screen):

- An ally defects on the very tick of a joint assault and fires on you in the second wave.
- Two sides march into the same neutral castle at the same moment.
- You overhear someone talking about you, or see "noise on the line".
- A player is eliminated; the endgame begins.

**Deliberately excluded**

- The frustrations of *Diplomacy*: long games, early elimination, tedious order writing,
  simultaneous-resolution paradoxes, retreats and disbands, waiting for everyone's orders.
- Turns, and the idle time they create.
- Abstract "support" orders, replaced by visible alliances.
- Unit types, which add rules and balancing work without serving any pillar. Terrain is limited to
  two castle kinds (pass and stronghold) and three specialties.
- A second victory condition beyond score and survival.

---

## 2. Glossary

| Term | Definition |
|---|---|
| Castle / region | A node of the map (capital or neutral castle). Castles are connected by fixed roads. |
| Capital | The castle a player owns at the start; that player is its *original owner*. |
| Neutral garrison | Neutral troops holding a neutral castle at the start ({neutral garrison} units). |
| Units | A player's troops, counted individually, each with strength 1. A player's units in one castle form one stack. |
| Total units | All of a player's units, including those marching and those in an alliance. |
| Alliance / ally | Allied players are allies everywhere on the map; an ally's ally is also an ally, and all mutually allied players form one alliance (R4.1). |
| Joint force | The allied units in one castle acting as one side: a leader plus supporters. |
| Leader / supporter | The player directing a joint force / a player who has joined it. Captures go to the leader. |
| Side | All units in one castle on the same side: one joint force, or one player's units outside any joint force. |
| Empty | A castle with no units and no neutral garrison. |
| Occupy | Units arriving at an empty castle stay there. |
| Hostile arrival | Arriving at a castle held by another side or a neutral garrison, other than a peaceful arrival. |
| Peaceful arrival | Arriving where allies are, or at an ally's castle (R4.2), or arriving after defecting on the march (delayed to the second wave). |
| Fight | The sides in a castle wear each other down by numbers (R5). |
| Defect | Leave one's alliance and fight former allies where they share a castle (R4.7). |
| Tick | The smallest unit of game time, {tick length}. "At the same time" means "on the same tick". |
| Vision | Castles where you or your allies have units, castles you or your allies own, and their neighbours (allies share vision). |
| Score | Territory points plus merit. |
| Merit | Points earned by the winning side of a fight (R5.5). |
| Endgame | The last {endgame length} of a match, when scoring is multiplied. |
| Marked | The non-eliminated player(s) with the highest score, and any player whose defection is exposed; their positions are visible to everyone. |
| Secret line | A private conversation between two players. |
| Alliance request | An alliance order sent to a player who is not yet an ally, waiting for them to accept (R4.8). |
| Intel card | A single-use card obtained by capturing a castle: *Scout* (watch) or *Spy* (tap). |
| Eliminated | A player with no castles and no units, alive or marching; they become a spectator. |

**On-screen wording.** The graphical client uses period vocabulary for some terms: alliance =
結盟 (leader = 盟主), accept = 准, secret line = envoy 密使 (open = 遣使, hang up = 召回, message =
密函), Scout card = 斥候, Spy card = 細作, eliminated = 覆滅, marked = 眾矢之的, exposed defection
= 叛跡敗露, production = 徵兵, send units = 出兵 (half/all = 半數/全軍), scoreboard = 功勳榜.
Rules and code use the glossary terms above.

---

## 3. Rules

Rules are grouped R1–R7 and cited as `R<group>.<item>`. Parameters appear in braces; their values
are in §4.

### R1 Setup and victory

- **R1.1** {players} players (maps exist for 2–8). Computer players fill seats without a human.
- **R1.2** Each player starts with one capital holding {starting units}. The remaining castles are
  neutral, each with {neutral garrison} neutral units unless the map or castle kind says otherwise.
- **R1.3** A match lasts {match length}. The last {endgame length} is the endgame: all scoring is
  multiplied by {endgame multiplier}.
- **R1.4** When time runs out the highest score wins (ties broken by total units, then shared). If
  only one non-eliminated player remains, the match ends early and that player wins.
- **R1.5** Elimination: a player who owns no castle and has no units is eliminated and becomes a
  spectator with full vision.

### R2 Castles and resources

- **R2.1** Every castle has an owner; neutral castles start without one and with a neutral garrison.
- **R2.2** Immediate capture: when a castle has no neutral garrison and only one player side in it
  (a joint force counts as its leader), and its current owner is not part of that side, the castle
  passes to that side at once. If the capturer's hand holds fewer than {hand limit} cards, they
  receive one random intel card.
- **R2.3** An owner keeps a castle after leaving it, until another side captures it under R2.2.
- **R2.4** Each castle gives its owner {castle score} per second (granted once per full second, so
  no fractions arise).
- **R2.9** Production: every {production interval}, each owned castle with no enemy present gains
  one unit for its owner, up to {castle cap} units in that castle. There is no global unit cap.
  After the capital protection period, a player who owns only one castle produces
  {last-castle multiplier} times as fast.
- **R2.10** Capital protection: for {capital protection} after the start, a capital still held by
  its original owner cannot be entered by others. Arriving units are turned back to their origin
  without fighting; the original owner and their allies are exempt (R4.3). Both parties are
  notified and the capital shows a countdown. Protection ends permanently once the capital changes
  hands.
- **R2.11** Pass: on a castle marked as a pass, the holding side (the owner's side, or the neutral
  garrison if not yet captured) fights at {pass defence}. Each capital's only road leads to its own
  pass, so a capital can be attacked only after its pass falls.
- **R2.12** Stronghold: the central stronghold has a neutral garrison of {stronghold garrison},
  scores {castle score} × {stronghold score multiplier} per second, and produces units
  {stronghold production multiplier} times as fast. A single player usually cannot take it alone.
- **R2.13** Specialties: an ordinary neutral castle (not a capital, pass or stronghold) may carry
  one specialty set by the map, enjoyed by whoever holds it. **Barracks**: production continues up
  to {barracks cap} instead of {castle cap}. **Fortress**: the holding side fights at
  {fortress defence}. **Prosperous**: scores {castle score} × {prosperous score multiplier} per
  second, with a neutral garrison of {prosperous garrison}. The graphical client labels each castle
  with a one-character tag of its kind.

### R3 Units and movement

- **R3.1** A player's units in one castle form one stack whose strength equals its size.
- **R3.2** Movement: choose a number of units in a castle and send them along a road to a
  neighbouring castle, taking {march time}. They leave the origin on the departure tick.
  - *Expedition* (an interface feature, not a separate rule): when a more distant castle is chosen,
    the client plans the shortest route through the player's own castles and sends one leg at a
    time, each an ordinary move taking {march time}. At every stop the route is recomputed from the
    current map; if no route remains, the units stop there.
- **R3.3** Marching units are in no castle: they provide no vision and cannot be attacked.
- **R3.4** Two groups marching in opposite directions along a road pass each other without meeting.
- **R3.5** Secret destination: on departure only the origin and the number of units are public;
  the destination is revealed on the arrival tick (see 5.5). If the reveal fails, the units return
  to their origin on that tick.
- **R3.6** On arrival, in order:
  1. Own units present: merge. If those units are in a joint force, the newcomers join it too.
  2. Allied units present, or an ally's castle: form one side with them under R4.2 (peaceful
     arrival).
  3. Empty castle: occupy it.
  4. Another side or a neutral garrison present: hostile arrival, which triggers a fight (R5).

### R4 Alliances and defection

- **R4.1** Alliance: once two players ally (R4.8), they are allies everywhere until one defects.
  Alliance is transitive: if A allies with B and B with C, then A and C are allies and the three
  form one alliance. Allies share vision (R6.1); score, elimination and victory remain individual.
- **R4.2** Joint force: allied units in the same castle form one side, and arriving there is
  peaceful. The leader is, in order: the castle's owner if present; otherwise the existing leader;
  otherwise the player with the most units (ties to the lower player id).
- **R4.3** Allied castles: allies may occupy and pass through each other's castles without capturing
  them. While the owner is absent, allied units defend the castle on the owner's behalf and it stays
  the owner's. Capital protection (R2.10) does not stop allies.
- **R4.4** Moving: each player moves only their own units. Departing units leave the joint force in
  that castle and combine with allies at the next castle under R4.2.
- **R4.5** Succession: when the leader has no units left or defects, the supporter with the most
  units takes over; ties go to the earlier joiner, then to the lower player id.
- **R4.6** Spoils: captures and intel cards go to the leader; merit is shared under R5.5.
- **R4.7** Defection: any ally may defect, leaving the whole alliance (all of their agreements end;
  agreements among the others are unaffected). Their units stay where they are.
  - Defecting inside a castle: an immediate fight with the former allies in that castle.
  - Defecting while marching: takes effect on arrival; the defector skips the first wave of the
    assault and fights the surviving sides in the second wave on the same tick.
  - Penalty: fights caused by defection award no merit, and the defector is visible to everyone,
    regardless of fog, for {exposure time}.
- **R4.8** Alliance request: issuing an alliance order to a player who is not yet an ally is a
  request. If they accept (or also request you), you become allies under R4.1. A request expires
  after {request timeout}, or when you and they (or their allies) fight in the same castle; until it
  is accepted you remain enemies and fight when you meet. A player may have one outstanding request
  at a time; a new one replaces the old. In the graphical client, pending requests appear as a
  seal badge on the Alliance button and at the top of the alliance panel, where one click accepts.

### R5 Combat

- **R5.1** Triggers: a hostile arrival, or a defection in a castle or on the march. No standoff
  persists in a castle; both waves are resolved within a single tick.
- **R5.2** Participants: every side in the castle, including a neutral garrison; a marching
  defector enters in the second wave.
- **R5.3** Resolution: every side loses as many units as the *second-largest* side has; sides
  reduced to zero are destroyed. At most one side survives.
- **R5.4** Loss sharing: a joint force's losses are split in proportion to its members' units at
  the start of the fight (rounded down). The remainder is assigned one unit at a time, starting with
  the leader and continuing in joining order.
- **R5.5** Merit: earned by the surviving player side (fights against neutral garrisons and fights
  caused by defection award none). For each destroyed enemy player side, merit = {merit
  coefficient} × that side's units × min(1, that side's units ÷ our units), counted at the start of
  the fight, in units of 0.01 points. A joint force divides merit in proportion to its members'
  units.
- **R5.6** Capital defence: while the original owner holds and defends their own capital, their
  side fights at {capital defence}. The pass (R2.11) and fortress (R2.13) bonuses apply when this
  one does not.

### R6 Intelligence and secret lines

- **R6.1** Vision is as defined in the glossary and shared by allies (R4.1). Marching units provide
  no vision (R3.3). Eliminated players see the whole map.
- **R6.2** Who sees what:

  | Scope | Information |
  |---|---|
  | Everyone | castle ownership, scoreboard, positions of marked and exposed players, who is on a secret line with whom, each player's hand size, that someone used a card, eliminations |
  | Within vision | unit counts and neutral garrisons per castle, joint-force composition, departures (origin and count), fights, defections |
  | Only yourself | march destinations, secret-line content, the kinds of your cards |

- **R6.4** Secret lines: a player can be on one line at a time. If the other player is free the
  line connects immediately; otherwise they show as busy. Either side may hang up at any time; a
  line with no messages for {line idle time} hangs up automatically.
- **R6.5** Quick phrases: besides free text, a line can carry quick phrases ("Attack {castle}
  together", "I'm heading to {castle}", "Stay away from {castle}", "Where are you going?").
- **R6.6** Intel cards: hand limit {hand limit}; one card per capture (R2.2); each is used once.
  - **Scout (watch):** choose a castle; it and its neighbours are visible to you for {watch time},
    including the destinations of marches leaving those castles during that time.
  - **Spy (tap):** choose two players; you see their secret line for {tap time}. Each of the two
    independently sees "noise on the line" with probability {noise chance}.

### R7 Tick processing order

- **R7.1** The game advances in ticks. A command issued by a player takes effect {input delay}
  ticks later.
- **R7.2** Each tick is processed in this order:
  1. Commands: allow list → defections → joining in place → secret lines → card use → departures
  2. Arrivals: reveals, capital-protection turn-backs (R2.10), merging, joining, marching
     defections, returns after failed reveals
  3. Fights: both waves resolved immediately (including neutral garrisons and marching defectors)
  4. Economy and state: immediate captures (with intel cards), production, scoring, elimination
- **R7.3** Within one step, events are processed in increasing player id.
- **R7.4** Offline: from the tick announced by the server, an offline player's commands are empty
  and their units stay where they are; their marching units return to their origin under R3.5.
- **R7.5** Return: a reconnecting player's commands count again from the return tick announced by
  the server.

---

## 4. Parameters

Two presets share the same rules and differ only in timing: the **short** preset (5 minutes, the
server default) and the **standard** preset (15 minutes, `zh-server --standard`). At load time the
engine converts every duration from seconds to ticks (seconds ÷ {tick length}); rules and code use
ticks internally. The presets are also available as `params/short.txt` and `params/standard.txt`.

### Game parameters

| Parameter | Standard | Short | Rule |
|---|---|---|---|
| players | 2–8 | 2–8 | R1.1 |
| starting units | 6 | 6 | R1.2 |
| neutral garrison | 4 | 4 | R1.2, R2.1 |
| match length | 15 min | 5 min | R1.3 |
| endgame length | last 3 min | last 1.5 min | R1.3 |
| endgame multiplier | 2 | 2 | R1.3 |
| castle score | 1 per second | 1 per second | R2.4 |
| production interval | 6 s | 6 s | R2.9 |
| castle cap | 20 | 20 | R2.9 |
| last-castle multiplier | 2 | 2 | R2.9 |
| capital protection | first 60 s | first 60 s | R2.10 |
| pass defence | 150% | 150% | R2.11 |
| stronghold garrison | 8 | 8 | R2.12 |
| stronghold score multiplier | 3 | 3 | R2.12 |
| stronghold production multiplier | 2 | 2 | R2.12 |
| barracks cap | 40 | 40 | R2.13 |
| fortress defence | 125% | 125% | R2.13 |
| prosperous score multiplier | 2 | 2 | R2.13 |
| prosperous garrison | 6 | 6 | R2.13 |
| march time | 9 s | 9 s | R3.2 |
| exposure time | 20 s | 15 s | R4.7 |
| request timeout | 30 s | 30 s | R4.8 |
| merit coefficient | 30 | 30 | R5.5 |
| capital defence | 150% | 150% | R5.6 |
| line idle time | 30 s | 30 s | R6.4 |
| hand limit | 2 | 2 | R6.6 |
| watch time | 20 s | 15 s | R6.6 |
| tap time | 60 s | 30 s | R6.6 |
| noise chance | 50% | 50% | R6.6 |

### Network parameters

| Parameter | Value | Used in |
|---|---|---|
| tick length | 0.25 s | glossary, 5.2 |
| input delay | 2 ticks | R7.1, 5.2 |
| stall report | after waiting 1.5 s for a player | 5.7 |
| disconnect timeout | heartbeat silent for 3 s | 5.7 |
| consistency check interval | every 20 ticks (5 s) | 5.8 |
| start countdown | 3 s (33 s when the graphical host enables the match intro, `zh-server --intro 30`) | 5.6 |
| mesh timeout | 10 s after the setup is sent | 5.6 |
| latency probe | every 1 s | 5.12 |
| server timer period | 0.1 s | 5.11 |

---

## 5. Architecture

Every client runs the complete game. Players exchange commands every tick and each computes the
same result with the same rules; no machine acts as referee. The server does not decide the
outcome: it starts matches, arbitrates disconnects, checks consistency, relays intel cards and
keeps the command log of the whole match.

### 5.1 Overview

- **Roles:** one server, N clients (human or computer players, using the identical protocol), and
  optional spectators.
- **Two planes:**
  - **Data plane (mesh):** every pair of players is directly connected; 8 players means up to 28
    links. It carries tick commands (`TICK_CMDS`) and secret-line messages (`LINE`).
  - **Control plane (star):** each player also has one connection to the server. It carries
    `JOIN`, `GAME_SETUP`, `START`, `CMD_COPY`, `FINGERPRINT`, disconnect handling, intel cards and
    `RESULT`/`END`.
- **Server responsibilities:** matchmaking (accepting players, filling seats with bots, starting
  the match), consistency checks (comparing world fingerprints every 5 seconds), arbitration
  (deciding from which tick a disconnected player is offline), plus the command log, intel-card
  relay and rejoin.
- **Transport:** TCP everywhere, because lockstep requires messages that are neither lost nor
  reordered; every connection sets `TCP_NODELAY`.
- **Framing:** a fixed header (1-byte type, 2-byte length, network byte order) followed by the
  payload. The receiver reassembles each frame to its full length before processing it, since a
  single `write` or `read` may transfer only part of a message.

| Traffic | Path |
|---|---|
| Tick commands | player ↔ player |
| Secret-line content | player ↔ player, only between the two parties. **Sole exception:** while a Spy card is active, the two tapped players also send a copy to the server, which forwards it to the spy (5.5). |
| Setup, heartbeats, disconnects, consistency checks, rejoin | player ↔ server |
| Command copies | player → server (one per tick; the server stores them and never computes) |
| Scout and Spy cards | player → server → player (the server acts as a switchboard) |

### 5.2 Tick flow

1. Each tick lasts {tick length}. A command issued on tick t is scheduled for tick t + {input delay}.
2. On every tick, each client sends the commands scheduled for t + {input delay} to every other
   player; when there are none it sends an explicit empty list.
3. The same payload is also sent to the server as a copy. The server stores it by tick; it never
   waits, computes, or holds anyone back.
4. A client computes tick t, in the order of R7.2, only after it has received tick t's commands
   from every online player.
5. Otherwise it waits, and the status bar shows whom it is waiting for; long waits are handled by
   5.7.
6. Clocks need not be synchronized: a faster client naturally aligns with the others while waiting.

Because the rules (R7) are already written as "process each tick in order", the architecture runs
the rules directly without any additional mechanism.

### 5.3 Commands

Tick payload: `tick u32 | n u8 | n × (op u8 + fields)`; multi-byte fields are big-endian.

| Op | Command | Fields | Rule |
|---|---|---|---|
| 0x01 | Depart | origin u8, count u16, departure id u16, commitment[32] | R3.2, R3.5 |
| 0x02 | Reveal | departure id u16, destination u8, nonce[16]; sent on tick *departure + march ticks − input delay*, so that it executes exactly on the arrival tick | R3.5 |
| 0x03 | Join / ally | target player, castle (only decides where the message is shown) | R4.8 |
| 0x04 | Allow | add/remove, player (accepting is valid only while that player is requesting) | R4.8 |
| 0x05 | Defect | — | R4.7 |
| 0x07 | Secret line | open/close, peer | R6.4 |
| 0x08 | Use card | — (the kind is deliberately not included) | R6.6 |

### 5.4 Determinism

- Integers only: scores are kept in units of 0.01 points; ratios multiply before dividing.
- Randomness comes only from the shared seed: the server distributes the seed at the start, and
  every random decision in the engine uses the fixed algorithm splitmix64. `rand()`, floating point,
  clocks and pointer addresses are forbidden.
- Exception for intel-card kinds: if they derived from the shared seed, every client could compute
  everyone's hand. The server therefore rolls them with its own generator and tells only the holder.
- Ties always follow fixed rules (R4.5, R7.3).
- Consistency: world-state fingerprints verify that all clients agree (5.8). A fingerprint is a
  hash of the public state serialized in a fixed order, covering alliances, RNG state, offline and
  eliminated flags, exposure and marches.
- `PROTO_VERSION` is incremented whenever the wire format **or engine behaviour** changes; the
  server refuses clients with a different version.

### 5.5 Fog of war and secrets

Principle: data needed for computation is held by everyone; secrets not yet needed are truly
hidden.

| Information | Handling | Visible to a modified client? |
|---|---|---|
| Unit positions, joint forces, neutral garrisons | held by every client; only what is in vision is drawn | yes (display-level fog; assumes unmodified clients) |
| March destinations | on departure only the commitment SHA-256(destination ‖ nonce ‖ departure id) is sent; it is revealed and verified by every client on the arrival tick | no |
| Secret-line content | sent directly between the two parties | no (a tapped line is also copied via the server to the spy) |
| Card kinds | rolled by the server and told privately to the holder | no |

Positional fog can only be enforced at the display level: every client must compute every fight,
so it must hold the whole map. This is the accepted cost of a decentralized architecture (see §7).

**Scout card flow**

1. The user sends a "use card" command in the tick stream (without the kind) and privately tells
   the server: Scout, which castle.
2. Castle visibility: the data is already in the user's client and is simply drawn.
3. Destinations: the server tells every other client "these castles are watched until tick T"
   (without naming the watcher). Each client hands over to the server the destination and nonce of
   its own units that departed from those castles during the period and are still marching; the
   server verifies them against the commitments and forwards them to the watcher.

**Spy card flow**

1. The user privately tells the server: Spy, players A and B.
2. The server privately tells A's and B's clients: until tick T, copy your line to the server; the
   server forwards the copies to the spy. This is the only case in which secret-line traffic passes
   through the server.
3. The server rolls once for each of A and B to decide whether they see "noise on the line".

### 5.6 Match start

1. A client first opens a port for peers, then connects to the server and sends `JOIN` (protocol
   version, name, its port).
2. When {players} have joined, or the host starts the match, the server fills empty seats by
   starting computer players with `fork` + `exec`.
3. The server sends `GAME_SETUP` to everyone: player id, map, parameters, shared seed, and every
   player's address and port (the source IP the server observed).
4. Mesh: the lower id dials the higher id and first sends `HELLO` (id and mesh epoch). Failed dials
   retry every 2 seconds; whenever its links change, a client reports `MESH_STATUS` (whom it is
   linked with) to the server.
5. Once fully linked, the client reports `MESH_DONE`. When everyone is done the server sends
   `START`; after {start countdown} the match begins at tick 0. Nobody has issued commands for the
   first {input delay} ticks, so those ticks are empty.
6. From the start the server records the seed, parameters, map content, address table and then
   every tick's command copies.
7. Mesh timeout: if not everyone is linked {mesh timeout} after the setup was sent (or someone
   leaves during meshing), the server uses the mesh reports to find who cannot connect. It
   repeatedly removes the player missing the most links (a link counts only when both ends report
   it; ties remove the higher id) until the rest are fully connected. Removed players receive
   `REFUSED` with the reason and their seats go to bots (keeping their ids). The server increments
   the mesh epoch and resends the setup; links between unchanged seats are kept, others are dialed
   again, and `HELLO`/`MESH_DONE` from older epochs are ignored. After three failed rounds the match
   is cancelled.

### 5.7 Disconnects

**Problem.** Before disconnecting, X may have sent its tick-t commands to A but not to C. A has
already computed tick t with them, while C will wait forever. Declaring "X is offline from tick t"
would make A and C diverge permanently. This is the classic *partial delivery* problem.

**Resolution**

1. A player who has waited more than {stall report} for X sends `STALL_REPORT` to the server.
2. Once the server confirms that X's heartbeat has been silent for {disconnect timeout} (or X's
   connection has closed), it sends `CMD_QUERY` to everyone: which of X's ticks do you hold?
3. Players reply with `CMD_INVENTORY`. The server merges the replies with its own log (the content
   for a given tick is necessarily identical, since X sent it) and finds the last tick L that
   anyone received.
4. The server sends `OFFLINE`: it supplies the missing commands to those who lack them and declares
   X offline from tick L + 1.
5. X's units are then handled by R7.4.

**Single broken link (backup relay).** If X's connection to the server is healthy but A cannot
receive X's commands, A still sends `STALL_REPORT`. Seeing X's heartbeat within the last 1.5
seconds, the server concludes that only the A–X link is broken: it forwards to A its copies of X's
commands from the stuck tick onward, and then every new copy as it arrives (`RELAY`), until the end
of the match. X reports A in the same way, so both directions go through the server. This is the
only case in which the data plane passes through the server, and only for that link. Relayed
commands are identical to direct ones and duplicates are discarded. If X has in fact disconnected,
the heartbeat timeout triggers the normal procedure above and the relay stops.

**Rejoin**

1. X joins again with the same name. The server matches the name to an offline seat and hands that
   seat to the new connection (state *rejoining*).
2. The server sends a welcome (`REJOIN`, from tick 0), the setup, the intel cards X still holds,
   and the complete command log from tick 0 (`CMD_LOG`, in chunks of at most 64 KB). Records logged
   while X catches up are forwarded as well.
3. X replays the log through its own engine and, once caught up, sends `REJOIN_READY`.
4. The server chooses the return tick R = newest logged tick + 1 + 3 seconds, logs it, and
   announces `REJOIN{X, R, address, port}` to everyone.
5. The lower id of each pair dials X again and resends commands sent before the link was rebuilt.
   From R on, every client counts X's commands again (R7.5).
6. Edge cases: a disconnect while catching up returns the seat to offline; a disconnect after the
   return follows the normal procedure with an offline tick no earlier than R; a rejoin is refused
   if the name is still online, is not in this match, or fewer than about 10 seconds remain.

**Server disconnect.** The game continues, since game commands never pass through the server; only
disconnect handling, intel cards, consistency checks and the command log are suspended.

### 5.8 Consistency checks and resynchronization

- Every {consistency check interval}, each client hashes the public world state (excluding private
  data such as card kinds and destinations) and sends the fingerprint to the server.
- The server compares them. If they all match, nothing happens; otherwise it sends `DESYNC` to
  everyone and logs the tick and the clients that differ.
- **Resynchronization:** the minority receives a complete world from the majority and replaces its
  own state. If there is no clear majority, the server replays its command log to that tick (with
  the same rules engine the clients use) to determine who is wrong.
  1. Each client keeps a copy of its world whenever it sends a fingerprint (the latest four) and
     the inputs of the latest 64 ticks.
  2. The server determines the correct fingerprint (the unique plurality; on a tie, by replaying
     the log) and sends `WORLD_REQ` to a client with that fingerprint.
  3. That client replies with `WORLD_DUMP` (fixed field order, big-endian, independent of compiler
     struct layout). The server verifies its fingerprint and forwards it as `RESYNC` to each client
     in the minority.
  4. The minority swaps in the world between two ticks, recomputes the following ticks from the
     retained inputs, and continues; the status bar returns to "consistent".
  5. Only one resynchronization runs at a time; later mismatches trigger another one.

### 5.9 Message types

Type ranges: `0x01–0x1F` player → server, `0x20–0x3F` server → player, `0x40–0x4F` player ↔ player.
Names are those in `src/net/proto.h`.

| Direction | Message | Content | Name |
|---|---|---|---|
| player → server | Join | protocol version, name, P2P port | `MSG_JOIN` |
| player → server | Mesh done | mesh epoch | `MSG_MESH_DONE` |
| player ↔ server | Heartbeat | send time (echoed by the server to measure delay) | `MSG_HEARTBEAT` |
| player → server | Stall report | peer, stuck tick | `MSG_STALL_REPORT` |
| player → server | Command inventory | peer, commands held | `MSG_CMD_INVENTORY` |
| player → server | World fingerprint | tick, fingerprint | `MSG_FINGERPRINT` |
| player → server | Card use | kind, target | `MSG_CARD_USE` |
| player → server | Card claim | tick, captured castle | `MSG_FILE_TAKEN` |
| player → server | Destination handover | departure id, destination, nonce | `MSG_DEST_DELIVER` |
| player → server | Line copy | message (only while tapped) | `MSG_LINE_COPY` |
| player → server | Result | final fingerprint | `MSG_RESULT` |
| player → server | Command copy | tick, command list (same as tick commands) | `MSG_CMD_COPY` |
| player → server | Rejoin ready | — | `MSG_REJOIN_READY` |
| player → server | Mesh status | mesh epoch, linked peers | `MSG_MESH_STATUS` |
| player → server | World dump | tick, the world at that tick (reply to a world request) | `MSG_WORLD_DUMP` |
| player → server | Pick nation | the capital the player wants to start from | `MSG_PICK_NATION` |
| spectator → server | Spectate | protocol version (then heartbeats only) | `MSG_SPECTATE` |
| server → player | Game setup | id, map, parameters, seed, address table | `MSG_GAME_SETUP` |
| server → player | Start | countdown | `MSG_START` |
| server → player | Command query | peer | `MSG_CMD_QUERY` |
| server → player | Offline | peer, first offline tick, missing commands | `MSG_OFFLINE` |
| server → player | Card kind | kind | `MSG_CARD_KIND` |
| server → player | Watch notice | castles, expiry (watcher not named) | `MSG_WATCH_NOTICE` |
| server → player | Watch result | departure id, destination | `MSG_WATCH_RESULT` |
| server → player | Tap begin / end | peers, expiry | `MSG_TAP_BEGIN` / `MSG_TAP_END` |
| server → player | Tap content | message | `MSG_TAP_CONTENT` |
| server → player | Noise | — | `MSG_NOISE` |
| server → player | Desync | tick, mismatching players | `MSG_DESYNC` |
| server → player | End | AGREE (all final fingerprints match) or DISAGREE | `MSG_END` |
| server → player | Command log | commands from tick 0, in chunks | `MSG_CMD_LOG` |
| server → player | Rejoin welcome / announcement | player, return tick, address, port | `MSG_REJOIN` |
| server → player | Lobby | seats, length, map and its seat limit, joined names and chosen nations | `MSG_LOBBY` |
| server → player | Refused | reason (displayed to the player); the connection then closes | `MSG_REFUSED` |
| server → player | Relay | peer, that peer's tick commands (only when a single link is broken) | `MSG_RELAY` |
| server → player | World request | tick (after a desync, to a client with the correct fingerprint) | `MSG_WORLD_REQ` |
| server → player | Resync | tick, the correct world (to clients with a wrong fingerprint) | `MSG_RESYNC` |
| player ↔ player | Hello | player id, mesh epoch | `MSG_HELLO` |
| player ↔ player | Ping / pong | send time | `MSG_PING` / `MSG_PONG` |
| player ↔ player | Tick commands | tick, command list (5.3) | `MSG_TICK_CMDS` |
| player ↔ player | Secret line | text or quick phrase | `MSG_LINE` |

A spectator receives from the server: the setup (without addresses), the command log (up to the
present when it connects, then each record live), and the end message.

### 5.10 State machines

"Unexpected" means the message should not arrive in that state: it is ignored and logged, and never
crashes the program. "—" means the event cannot occur.

**Server:** waiting for players → meshing → playing → finished. Each seat also has a sub-state:
normal → suspected → handling disconnect → offline → rejoining → normal. A suspected seat can return
to normal.

| Message / event | Waiting | Meshing | Playing | Finished |
|---|---|---|---|---|
| Join | register; when full, add bots, send setup, go to *meshing*; otherwise broadcast the lobby | take an empty seat during a refill, otherwise refuse | if the name matches an offline seat, start a rejoin (5.7); otherwise refuse | refuse |
| Host starts | add bots, send setup, go to *meshing* | ignore | ignore | ignore |
| Mesh done | unexpected | record; when all are done, send `START`, go to *playing* | ignore | ignore |
| Mesh status | unexpected | record (current epoch only) | unexpected | unexpected |
| Mesh timeout (timer) | — | remove unreachable players, add bots, increment epoch, resend setup | — | — |
| Heartbeat | update | update | update; a suspected seat returns to normal | ignore |
| Stall report | unexpected | unexpected | peer's heartbeat healthy: start relay; otherwise mark the peer suspected | ignore |
| Heartbeat timeout (timer) | remove the player | treat as mesh timeout | mark as handling disconnect, send `CMD_QUERY` | ignore |
| Command inventory | unexpected | unexpected | merge; when all have replied, send `OFFLINE` | ignore |
| World fingerprint | unexpected | unexpected | compare; on mismatch send `DESYNC` and request a world from the correct side | ignore |
| World dump | unexpected | unexpected | if the fingerprint matches, forward to the minority (resync) | ignore |
| Command copy | unexpected | unexpected | store by tick; forward to any rejoining player | ignore |
| Card use, card claim, destination handover, line copy | unexpected | unexpected | handle per 5.5 | ignore |
| Rejoin ready | unexpected | unexpected | choose the return tick and announce it (5.7) | ignore |
| Result | unexpected | unexpected | record; when every online player has reported, send `END`: **AGREE only if all match, DISAGREE if any differs**; go to *finished* | record |
| Connection lost | remove the player and broadcast the lobby | treat as mesh timeout | treat as heartbeat timeout | ignore |

**Client:** connecting → waiting for start → meshing → ready → playing (internally *advancing* or
*waiting for commands*) → finished.

| Message / event | Waiting | Meshing | Ready | Playing | Finished |
|---|---|---|---|---|---|
| Game setup | store, start meshing, go to *meshing* | re-mesh (links to unchanged seats are kept) | re-mesh, back to *meshing* | unexpected | ignore |
| Lobby | update the lobby screen | unexpected | unexpected | unexpected | unexpected |
| Refused | show the reason and exit (the graphical client returns to the start screen) | same | same | show the reason | ignore |
| Hello | buffer | current epoch: register, send `MESH_DONE` when complete, go to *ready*; newer epochs are buffered; older ones closed | unexpected | unexpected (except re-meshing after a rejoin) | ignore |
| Start | unexpected | unexpected | set tick 0, go to *playing* | ignore | ignore |
| Rejoin welcome | take the setup and log, replay to catch up, go to *playing* | unexpected | unexpected | unexpected | ignore |
| Tick commands | unexpected | buffer | buffer | store for that tick; advance when complete; ticks out of range are unexpected | ignore |
| Tick timer (local) | — | — | — | send this tick's commands; advance if complete, otherwise *wait* | — |
| Wait timeout (local) | — | — | — | send `STALL_REPORT` | — |
| Command query | unexpected | unexpected | unexpected | reply with `CMD_INVENTORY` | ignore |
| Offline | unexpected | unexpected | unexpected | insert the missing commands, mark offline, continue | ignore |
| Rejoin announcement | unexpected | unexpected | unexpected | the lower id redials and resends commands; count the player from the return tick | ignore |
| Secret line | unexpected | unexpected | unexpected | show if on a line with the sender, otherwise discard | ignore |
| Watch notice, tap begin/end | unexpected | unexpected | unexpected | cooperate per 5.5 | ignore |
| Card kind, watch result, tap content, noise | unexpected | unexpected | unexpected | update the hand or the screen | ignore |
| Desync | unexpected | unexpected | unexpected | notify and log | ignore |
| Relay | unexpected | unexpected | unexpected | store like direct tick commands; the status bar marks the player as relayed | ignore |
| World request | unexpected | unexpected | unexpected | send the retained world for that tick | ignore |
| Resync | unexpected | unexpected | unexpected | swap in the world between ticks and recompute | ignore |
| Match timer (local) | — | — | — | send `RESULT`, go to *finished* | — |
| End | unexpected | unexpected | unexpected | show ranking and AGREE/DISAGREE, go to *finished* | show ranking |
| A peer's connection lost | — | wait for the server | wait for the server | keep waiting; handled by 5.7 | ignore |
| Server connection lost | exit | exit | exit | the game continues without disconnect handling, intel cards or consistency checks | ignore |

The *connecting* state only connects to the server, sends `JOIN` and moves to *waiting*; it retries
on failure.

### 5.11 Threads

**Client: three threads**

- **Network:** one `select` loop over the server connection, every peer connection and the listening
  socket; complete messages are placed on a queue.
- **Tick:** keeps time, sends each tick's commands, and advances the world once all commands have
  arrived.
- **Interface (main thread):** reads input, builds commands and draws the screen (ncurses or
  raylib; macOS requires windows on the main thread).

The threads share the world state, the command buffers and the message queue under a mutex. Typing
and drawing must never block the network, and the screen and secret lines must stay responsive
while waiting for other players' commands.

**Server: three threads**

- **Connection (main thread):** one `select` loop over all connections, stdin and the timer
  thread's pipe. Only this thread modifies match state, so no locking is required.
- **Timer:** every {server timer period} it writes one byte to a pipe (self-pipe pattern); on
  receipt the connection thread handles heartbeat timeouts, the end of the match and reaping bot
  processes.
- **Log writer:** writes command copies to the log file by tick; it receives them from the
  connection thread through a queue, so slow disk writes never stall connections.

Computer players are separate programs that the server starts with `fork` + `exec`.

### 5.12 Development and demonstration tools

- **Computer players:** separate programs using exactly the human protocol, with only the decision
  layer (`decide()`) replaced. Eight of them can run on one machine for testing.
- **LLM player:** `zh-client --bot --llm`, or `zh-server --llm-bots N` for the first N bots. Every 8
  seconds the player's own view (fog applied through `make_view`, scores, alliances, recent
  secret-line messages) is written as text and passed to `tools/llm_call.sh`, which calls the Claude
  API with structured output; each reply line is one action. Actions use the same command queue as
  human input, so they cannot cause a desync; on failure the built-in bot plays until the next
  successful call.
- **Command log and replay:** the server stores the seed, parameters, map content and every tick's
  commands (with offline and return markers) as a `.zhlog`; `zh-replay` replays it exactly and
  checks the final fingerprint. This reproduces bugs and lets recorded conflict scenarios be shown
  on demand. The graphical results screen can replay the match just played.
- **Network status bar:** current tick, whom the client is waiting for, direct links, server delay,
  consistency status, and each player's round-trip time. Peer latency is measured by sending `PING`
  on every link each {latency probe} and timing the echoed `PONG`; server delay uses the echoed
  heartbeat.
- **Spectator:** `zh-replay --watch HOST` (graphical: `zh-replay-gui --watch HOST`) receives the live
  command log from the server, sends no commands and joins no peer links, and shows the map without
  fog. Since it sends nothing, nobody waits for it; it advances only to ticks for which every
  player's commands have arrived, using the same logic as the clients. It may connect mid-match.
  `--check` follows the match headless and prints the final fingerprint.
- **Balance simulator `zh-sim`:** bots play thousands of matches directly through the engine (with
  random seat assignment) and report win rates per seat and per player id, fights and merit share
  (see [balance.md](balance.md)).
- **Parameter sandbox `zh-lab`:** a single-process engine with a live parameter panel.
- **Interfaces:** ncurses and raylib, both behind the same `ui.h` boundary.

### 5.13 Conflict scenarios

| Scenario | Conflict | Resolution |
|---|---|---|
| Two sides reach a castle on the same tick | both believe they arrived first | same-tick arrivals always fight; a neutral garrison counts as a side (R3.6, R5) |
| Defection on the arrival tick | which happens first | commands are processed before arrivals (R7.2); one tick later is too late |
| An ally defects while marching | defection vs. the assault | the defector skips the first wave and fights the survivors in the second wave on the same tick (R4.7, R5.2) |
| Revoking permission vs. arriving to join | which happens first | the allow list is processed first; the join fails and a fight follows (R3.6) |
| Disconnect with partial delivery | some clients received X's last commands, some did not | command query → fill the gaps → one common offline tick (5.7) |
| Return and disconnect again | offline and return on the same tick | they cancel out; a new offline tick is never earlier than the return tick (R7.5, 5.7) |
| A client computes incorrectly | worlds diverge | consistency check and resynchronization (5.8) |

All of these scenarios are covered by unit or integration tests.

### 5.14 Alternative considered: server-authoritative with client prediction

In this model the server is the final authority; each client runs the same rules to predict
locally and rolls back when the server's result differs. It routes everything through the server
and is easier to debug, but it makes the server a central arbiter. Deterministic lockstep was
chosen because it keeps the outcome decentralized and fits rules already written as ordered tick
processing.

| | Lockstep (chosen) | Server-authoritative + prediction |
|---|---|---|
| Who computes the outcome | every client; no referee | the server decides, clients predict |
| Connections | 28 between clients + 8 to the server | 8 to the server |
| Where races surface | 8 clients must reach identical results | a mispredicting client is rolled back |
| Fog of war | positions hidden only at display level | everything can be truly hidden |
| A slow player | everyone waits | only that player's commands arrive late |
| Main difficulty | identical computation on all machines, partial delivery | state history and rollback |
| Debugging | harder: an error may be on any machine | easier: the server is the single truth |

### 5.15 Message flow

```
              Client A                    server                    Client B
1 Join      JOIN(ver,name,port) ───────▶            ◀─────────────────── JOIN
            ◀──────────── GAME_SETUP (id, seed, map, addresses) ─────────▶   full or `start` → add bots
2 Mesh      HELLO ═══════════════════════════════════════════════════▶      (lower id → higher id)
            MESH_DONE ─────────────────▶            ◀───────────── MESH_DONE
            ◀──────────────── START(3000 ms) ──────────────────────────▶
3 Play      TICK_CMDS(t+2) ══════════════════════════════════════════▶      (B sends to A likewise)
  every     CMD_COPY ──────────────────▶ command log ◀───────────── CMD_COPY
  250 ms    FINGERPRINT(every 20) ─────▶ compare; mismatch → DESYNC ◀── FINGERPRINT
3' Drop     (B stops sending)
            STALL_REPORT(B, t) ────────▶ B's heartbeat silent 3 s
            ◀──────────── CMD_QUERY(B) ───────────────▶ (other online players)
            CMD_INVENTORY ─────────────▶ merge, find L
            ◀──────────── OFFLINE(B, L+1, missing commands) ─▶
3'' Rejoin  (B restarts)                 ◀──────────────────── JOIN(same name)
                                         REJOIN(from 0), GAME_SETUP, CMD_LOG×n ─▶
                                         ◀──────────────────── REJOIN_READY
            ◀──────────── REJOIN(B, R, ip, port) ─────────────────────▶
            HELLO ═══════════════════════════════════════════════════▶      relinked; B counts from R
4 End       RESULT(final fp) ──────────▶            ◀────────────── RESULT
            ◀──────────── END(AGREE / DISAGREE) ──────────────────────▶      AGREE → exit 0
```

`═══▶` is the data plane (player ↔ player); `───▶` is the control plane (player ↔ server).

### 5.16 Implementation notes

The engine is a pure function of its inputs and is shared by clients, the server's arbitration,
the replay tool, the spectator, the simulator and the bots:

```c
void     engine_init(World *w, const Map *m, const Params *p, uint64_t seed, int nPlayers);
void     engine_step(World *w, const TickInput *in, int tick, Events *out); /* order of R7.2 */
uint64_t world_fingerprint(const World *w);               /* public state only */
void     make_view(const World *w, int player, View *out); /* fog of war (R6.2) */
```

- The engine uses no floating point, clock, `rand()` or `malloc`; `World` consists of fixed-size
  arrays so it can be copied or compared as one block. `engine_cmd_valid` filters every command at
  the start of `engine_step`, so malformed input from a faulty or modified client is dropped
  identically everywhere instead of causing divergence.
- `make_view()` is the only way the interface reads the world, so fog is implemented in one place.
- Clients send through a single exit (direct link or relay), and keyboard, bots, LLM and replay all
  feed one command queue; the tick thread never waits on the LLM.
- The tick thread publishes a copy of `World` every tick; the interface reads only that copy on the
  main thread.
- Each client keeps the commands it sent in the last 64 ticks, used by the command query (5.7) and
  the backup relay.
- The command log header stores `PROTO_VERSION`, all parameters and the full map content (not its
  file name), so older logs remain replayable.
- Maps are text files: `node` lines give a castle's id, kind, coordinates and name; `edge` lines
  give roads; optional lines add specialties, per-player-count balance adjustments, nations, and
  decorative rivers, mountains, seas and labels for the graphical client. `tools/gen_maps.py`
  generates the symmetric maps.

---

## 6. Implementation status

| Area | Spec | Status |
|---|---|---|
| Rules R1–R7 | §3 | complete (`src/core/engine.c`; unit tests include the conflict scenarios of 5.13) |
| Lockstep, commit-reveal, fog of war | 5.2–5.5 | complete |
| Match start and mesh, including mesh timeout and bot replacement | 5.6 | complete (integration test `mesh`) |
| Disconnects with partial delivery | 5.7 | complete (integration tests: kill, two simultaneous kills, freeze, partial delivery) |
| Rejoin | 5.7, R7.5 | complete (active watches and taps are restored; refused rejoins explain why) |
| Backup relay | 5.7 | complete (integration test `relay`) |
| Consistency checks and resynchronization | 5.8 | complete (integration tests `resync4`, `resync2`) |
| Intel cards | R6.6, 5.5 | complete |
| State machines and threads | 5.10, 5.11 | complete (three threads each in server and client) |
| Replay | 5.12 | complete (`zh-replay`, `zh-replay-gui`, in-client replay) |
| Network status bar | 5.12 | complete (tick, waiting for, links, server delay, consistency, per-player latency) |
| Spectator | 5.12 | complete (integration test `spectate` checks it computes the same fingerprint) |
| Elimination and early finish | R1.4, R1.5 | complete |
| Maps | 5.16 | symmetric maps for 2–8 players with passes, strongholds and specialties; four historical maps (see [balance.md](balance.md)) |
| Graphical client | — | complete (raylib: lobby, settings, sound, match intro, results and replay) |
| LLM player | 5.12 | complete (integration test `llm` uses a stand-in response) |
| Balance simulator and parameter sandbox | 5.12 | complete (`zh-sim`, `zh-lab`) |

Known limitations: positional fog is enforced only at the display level (§5.5); a rejoining player
is identified by name only; LAN play requires clients to accept inbound connections.

---

## 7. Design decisions

| Decision | Alternatives considered | Rationale |
|---|---|---|
| Real-time rather than turn-based | simultaneous-reveal turns | simultaneous reveal designs conflicts away; real time produces genuine conflicts between clients, which the architecture must resolve |
| Visible joint forces instead of abstract support | +1 strength from adjacent support | support is abstract; joint forces are visible, resolve allies arriving together, and make betrayal more dramatic |
| Attrition combat | larger side wins outright | attrition gives meaning to "you weaken them, I finish them" and leaves room for betrayal |
| Merit scaled by min(1, enemy ÷ own) | counting kills only, plus special cases | no merit for overwhelming a weaker side; one general rule replaces special cases |
| Partial fog with marked leaders | fully public or fully hidden | full information leaves no room for lies; full fog hides betrayals and the leader |
| Two-level fog: positions at display level, destinations, lines and cards truly hidden | server filters by vision; region owners exchange positions | whoever computes must know; a decentralized design accepts that positional fog cannot stop modified clients |
| Deterministic lockstep (P2P mesh data plane, star control plane) | server-authoritative; region-owner arbitration | decentralized outcome, simplest correct fit for tick-ordered rules (see 5.14) |
| TCP full mesh | UDP; relaying everything through the server | lockstep needs reliable, ordered delivery; relaying everything would reduce the game to a message pipe |
| Server keeps a copy of every tick's commands | control only; server as referee | the log underpins disconnect arbitration, rejoin, spectating, relay and resync, while the server stays off the critical path |
| Intel-card kinds rolled by the server | derived from the shared seed | a shared seed would reveal everyone's hand |
| Text secret lines | voice | text lets the LLM player negotiate too |
| Separate timer thread with self-pipe | timeouts inside `select` | the clock is independent while state is still modified by one thread only |
| AGREE only when every final fingerprint matches | majority agreement | under lockstep any difference indicates a bug and must be visible |
| Castle graph with elimination | grid with pickups and no elimination | less information on screen; captures are immediate and rewards concentrate on castles; elimination adds endgame pressure |
| Passes, strongholds and specialties; ~3 castles per player | identical castles; longer roads | gives places worth defending or contesting; road lengths are avoided because arrival time would leak secret destinations |
| Alliance requests answered by the recipient | a pre-set permission list; pop-up dialogs | players respond only when someone asks; no dialog blocks the real-time screen |
| Map-wide, transitive alliances with individual victory | alliances valid in one castle only; shared victory | intuitive and stateless; individual victory preserves the reason to defect |
| Expeditions as automatic leg-by-leg marches | instant long moves; engine-level route checks | every leg is an ordinary march, so secrecy rules, engine and protocol are unchanged |

---

## 8. References

**Architecture**

- Paul Bettner and Mark Terrano, *1500 Archers on a 28.8: Network Programming in Age of Empires and
  Beyond*, GDC 2001. Each machine runs the same simulation and exchanges only commands; commands are
  scheduled two turns ahead; players are fully connected; checksums detect desyncs; recorded games
  replay exactly. It notes that command latency below 250 ms is unnoticeable and up to 500 ms still
  playable, and that consistent latency matters more than low latency; hence a 0.25 s tick and
  0.5 s input delay. It also acknowledges that revealing hidden information on a local machine
  remains possible, as in our display-level fog. (They use UDP with their own ordering; we use TCP
  on a LAN.)
- Glenn Fiedler, *Deterministic Lockstep*, Gaffer On Games: send inputs, not state; the difficulty
  is exact determinism; over TCP, delay or loss stalls the simulation.
- Glenn Fiedler, *What Every Programmer Needs To Know About Game Networking*: the origins of
  peer-to-peer lockstep and why it still suits real-time strategy games.

**Game design**

- *Diplomacy* (Allan B. Calhamer): alliances, betrayal, unenforced agreements.
- *Speak* (Steam app 4628160, demo): private negotiation, plotting, short sessions.
- *Subterfuge*: travel takes time; real-time diplomacy.
- Methods: systematic design, the MDA framework (Hunicke, LeBlanc, Zubek), design pillars,
  one-page design.

---
---

<a id="縱橫設計規格"></a>

# 縱橫：設計規格

[English](#zongheng-design-specification) · **中文**

本文件定義《縱橫》的遊戲規則、參數與網路架構，是實作的唯一依據。規則以「R組.條」編號，架構以「5.x」編號，原始碼中的註解會引用這些編號。名詞只在名詞表（第二節）定義，數值只在參數表（第四節）設定；規則以〔 〕引用參數，例如〔行軍時間〕。

目錄：一、遊戲說明　二、名詞表　三、規則　四、參數　五、架構　六、實作狀態　七、設計決策　八、參考資料

---

## 一、遊戲說明

**一句話**：合作才能以小搏大，但最後只有一個贏家；在看不清楚的局勢裡，判斷身旁的盟友什麼時候會倒戈。

**一分鐘說明**：地圖是由道路連接的城池網路。每位玩家開局擁有一座主城，其餘城池由中立守軍駐守。消滅一座城的守軍就立即佔領，並獲得一張情報卡。每座城每秒為城主得分，並各自徵兵。你可以和其他玩家結盟一起攻城，但盟友隨時可能倒戈直接開火，代價是不得戰功並全場曝光。地圖有戰爭迷霧，要靠密線與情報卡判斷誰在說謊。收網時所有得分加倍；時間到時積分最高者，或最後存活的玩家獲勝。

**設計支柱**（每條規則至少要服務其中一項）：

1. **合作才能以小搏大**：結盟可以合併兵力攻下重鎮或強敵，戰功公式也獎勵以寡擊眾。
2. **倒戈看時機**：約定沒有強制力；倒戈會立即開火，但要付出不得戰功與全場曝光的代價，收網則逼使同盟破裂。
3. **看不清楚的局勢**：戰爭迷霧讓說謊有空間，情報卡與密線才有價值。

**限制條件**：一局在〔局長〕以內；規則一分鐘講完；每個人隨時都有事做，沒有等待回合的空檔；畫面簡潔直覺，所有獎勵都來自奪城。

**核心循環**：派兵奪取中立城或敵城 → 擴大得分、兵力與情報 → 兵力不足就找人結盟 → 判斷對方是否可信 → 合作或倒戈。

**一局的節奏**

| 階段 | 時間 | 玩家在做什麼 |
|---|---|---|
| 開局 | 前約 1.5 分鐘 | 從主城出發，結盟或獨自攻打中立守軍，取得第一批情報卡 |
| 中盤 | 到收網前 | 擴大城池與產兵優勢，以密線與情報試探，領先者成為目標 |
| 收網 | 最後〔收網時間〕 | 得分加倍；只有一人能贏，同盟破裂、決戰奪城 |

**高光時刻**（畫面上特別醒目）：

- 一起攻城時，盟友在抵達那一拍倒戈，於第二波對你開火。
- 兩方同時衝進同一座中立城。
- 監聽到有人在談論你，或看到「線路有雜音」。
- 有玩家遭到淘汰、收網開始。

**刻意排除的設計**

- *Diplomacy* 令人煩躁之處：局太長、太早被淘汰、寫指令繁瑣、同時結算的規則悖論、撤退與解散的雜務、等待所有人下令。
- 回合制，以及它造成的等待。
- 抽象的「支援」，改為看得見的結盟。
- 兵種：增加規則與平衡工作，卻不服務任何支柱。地形只保留兩種城池（關隘、重鎮）與三種特產。
- 積分與存活以外的勝利條件。

---

## 二、名詞表

| 名詞 | 定義 |
|---|---|
| 城池／區域 | 地圖上的一個節點（主城或中立城），城池之間以固定的道路相連。 |
| 主城 | 每位玩家開局擁有的城池；該玩家是它的「原主」。 |
| 中立守軍 | 開局駐守中立城的中立部隊（〔中立守軍數〕人）。 |
| 人馬 | 玩家的部隊，以人計，每人戰力 1。同一城裡自己的人馬合成一疊。 |
| 總人數 | 玩家所有的人馬，包括行軍中與在聯手中的。 |
| 同盟／盟友 | 結盟的玩家在全圖互為盟友；盟友的盟友也是盟友，所有互為盟友的玩家組成一個同盟（R4.1）。 |
| 聯手 | 同一城裡盟友的人馬合成的一方：一位帶頭者加上協力者。 |
| 帶頭者／協力者 | 主導聯手的玩家／加入聯手的玩家。奪城歸帶頭者。 |
| 一方 | 同一城裡同一陣營的人馬：一個聯手，或一位不在聯手中的玩家的人馬。 |
| 無人 | 城池裡沒有任何人馬，也沒有中立守軍。 |
| 進駐 | 人馬抵達無人的城池後留在那裡。 |
| 進攻抵達 | 抵達有別方或中立守軍的城池，且不屬於和平抵達。 |
| 和平抵達 | 抵達盟友所在處或盟友的城池（R4.2），或行軍中倒戈後抵達（延至第二波）。 |
| 交火 | 一城內各方依人數互相消耗（R5）。 |
| 倒戈 | 退出同盟，並與同城的前盟友交火（R4.7）。 |
| 拍（tick） | 遊戲時間的最小單位，長度〔拍長〕。「同時」即「同一拍」。 |
| 視野 | 有你或盟友人馬的城池、你或盟友擁有的城池，以及它們的相鄰城池（盟友共用視野）。 |
| 積分 | 地盤分加上戰功。 |
| 戰功 | 交火勝方取得的積分（R5.5）。 |
| 收網 | 一局的最後〔收網時間〕，得分加倍。 |
| 被盯上 | 未淘汰玩家中積分最高者（同分皆算），以及倒戈曝光中的玩家；其位置全場可見。 |
| 密線 | 兩位玩家之間的私人對話。 |
| 求盟 | 向還不是盟友的玩家下結盟令，等待對方准許（R4.8）。 |
| 情報卡 | 奪城時獲得的一次性卡片，分為「監視」與「監聽」兩種。 |
| 淘汰 | 玩家沒有任何城池，場上與行軍中也沒有任何人馬；轉為觀戰。 |

**畫面用詞**：圖形版部分名詞採用較具時代感的說法：聯手／同盟＝結盟（帶頭者＝盟主）、允許加入＝准、密線＝密使（開密線＝遣使、掛斷＝召回、密線訊息＝密函）、監視卡＝斥候、監聽卡＝細作、淘汰＝覆滅、被盯上＝眾矢之的、倒戈曝光＝叛跡敗露、產兵＝徵兵、派兵＝出兵（一半／全部＝半數／全軍）、積分榜＝功勳榜。規則與程式使用上表名詞。

---

## 三、規則

規則分為 R1–R7 七組，以「R組.條」引用。〔 〕內為參數，數值見第四節。

### R1 開局與勝負

- **R1.1** 人數〔人數〕（2 至 8 人皆有地圖）。沒有真人的座位由電腦玩家補上。
- **R1.2** 每位玩家開局擁有 1 座主城，城內有〔開局人數〕人。其餘為中立城，除非地圖或城池種類另有規定，每座駐有〔中立守軍數〕名中立守軍。
- **R1.3** 一局〔局長〕。最後〔收網時間〕為收網：所有得分乘以〔收網倍率〕。
- **R1.4** 時間到時積分最高者獲勝（同分比總人數，再同分則並列）。若只剩 1 位未淘汰玩家，對局提前結束，該玩家獲勝。
- **R1.5** 淘汰：沒有城池且總人數為 0 的玩家遭到淘汰，轉為可看見全圖的觀戰視角。

### R2 城池與資源

- **R2.1** 每座城池都有所有者；中立城開局沒有所有者，並有中立守軍。
- **R2.2** 即時佔領：當城內沒有中立守軍、只有一方玩家（聯手以帶頭者計），且目前所有者不屬於該方時，該城立即歸該方所有。若佔領者手牌未滿〔手牌上限〕，隨即獲得 1 張隨機情報卡。
- **R2.3** 所有者離開後仍保有城池，直到別方依 R2.2 佔領。
- **R2.4** 每座城池每秒給所有者〔城池分〕（每滿 1 秒給一次，不產生小數）。
- **R2.9** 產兵：每〔城池產兵間隔〕，每座有主且無敵軍在場的城池為城主增加 1 人，直到該城達到〔單城駐軍上限〕；不設全局兵力上限。主城保護期結束後，只剩 1 座城的玩家產兵速度為〔單城產兵倍率〕倍。
- **R2.10** 主城開局保護：開局後〔主城保護時間〕內，仍在原主手中的主城不能被他人進入。抵達的人馬不交火，直接返回出發城；原主本人與其盟友不受限（R4.3）。雙方都會收到通知，主城顯示保護倒數。主城一旦易手即不再受保護。
- **R2.11** 關隘：標記為關隘的城池，守方（城主一方，或尚未被攻下時的中立守軍）交火時戰力為〔關隘防禦加成〕。每座主城唯一的道路通往自己的關隘，因此必須先破關才能攻打主城。
- **R2.12** 重鎮：位於中央的重鎮，中立守軍為〔重鎮守軍數〕，每秒得分為〔城池分〕×〔重鎮得分倍率〕，產兵速度為〔重鎮產兵倍率〕倍。單獨一人通常無法攻下。
- **R2.13** 特產：一般中立城（非主城、關隘、重鎮）可由地圖指定一種特產，由持有者享有。**兵營**：產兵上限為〔兵營駐軍上限〕而非〔單城駐軍上限〕；**要塞**：守方交火時戰力為〔要塞防禦加成〕；**富庶**：每秒得分為〔城池分〕×〔富庶得分倍率〕，中立守軍為〔富庶守軍數〕。圖形版在城名旁以一個字標示城池種類。

### R3 人馬與移動

- **R3.1** 同一城裡自己的人馬合成一疊，戰力等於人數。
- **R3.2** 移動：從一座城選取若干人，沿道路前往相鄰城池，需時〔行軍時間〕；出發那一拍即離開原城。
  - **遠征**（介面功能，不是另一條規則）：指定較遠的城池時，client 規劃只經過自己城池的最短路線，一段一段自動派出，每段都是一次普通移動、各需〔行軍時間〕。每到一站依當下的地圖重新規劃路線；若已無路可走，人馬停在該站。
- **R3.3** 行軍中的人馬不在任何城池：不提供視野，也不會被攻擊。
- **R3.4** 兩批人馬在同一條道路上相向而行時擦身而過，不會相遇。
- **R3.5** 目的地保密：出發時只公開出發城與人數，目的地在抵達那一拍揭曉（作法見 5.5）。揭曉失敗時，人馬在該拍返回出發城。
- **R3.6** 抵達時依序判斷：
  1. 城內有自己的人馬：合併。若那些人馬在聯手中，新到的也一併加入。
  2. 城內有盟友的人馬，或是盟友的城池：依 R4.2 合成一方（和平抵達）。
  3. 城池無人：進駐。
  4. 城內有別方或中立守軍：進攻抵達，觸發交火（R5）。

### R4 結盟與倒戈

- **R4.1** 同盟：兩位玩家結盟（R4.8）後，在全圖都是盟友，直到其中一人倒戈。同盟具遞移性：A 與 B、B 與 C 結盟，則 A 與 C 也是盟友，三人組成一個同盟。盟友共用視野（R6.1）；得分、淘汰與勝負各自計算。
- **R4.2** 聯手：同一城裡盟友的人馬合成一方，抵達時為和平抵達。帶頭者依序為：在場的城主；否則為原本的帶頭者；再不然為人數最多者（同數時玩家編號小者優先）。
- **R4.3** 盟友的城池：盟友可以進駐、通過彼此的城池而不奪城。城主不在時，盟友的人馬代為守城，城池仍歸城主。主城開局保護（R2.10）不阻擋盟友。
- **R4.4** 移動：每人只帶自己的人馬。離開的人馬退出該城的聯手，抵達下一城後再依 R4.2 與當地盟友合併。
- **R4.5** 接任：帶頭者人數歸零或倒戈時，由人數最多的協力者接任；同數時由較早加入者接任，再相同則由玩家編號小者接任。
- **R4.6** 戰果：奪城與情報卡歸帶頭者；戰功依 R5.5 分配。
- **R4.7** 倒戈：任何盟友都可以倒戈，即退出整個同盟（他與所有人的盟約一併作廢，其他人之間的盟約不受影響），人馬留在原地。
  - 在城中倒戈：立即與該城的前盟友交火。
  - 行軍中倒戈：抵達時生效；倒戈者不參加第一波攻城交火，於同一拍的第二波與存活的各方交火。
  - 懲罰：因倒戈引發的交火不給任何戰功，且倒戈者在〔倒戈曝光時間〕內無視迷霧、全場可見。
- **R4.8** 求盟：對還不是盟友的玩家下結盟令，即為向他求盟。對方准許（或也向你求盟）即結盟，之後依 R4.1 在全圖都是盟友。求盟在〔求盟時限〕後，或你與對方（或其盟友）在同一城交火時失效；准許之前雙方仍是敵軍，相遇照樣交火。同一時間只能向一人求盟，新的取代舊的。圖形版中，待回應的求盟以朱印標示在「結盟」按鈕上，並以朱紅列在結盟畫面最上方，點一下即可准許。

### R5 交火

- **R5.1** 觸發：進攻抵達，或在城中、行軍中倒戈。城內不留對峙狀態，兩波都在同一拍內結算完畢。
- **R5.2** 參與：城內所有的方，包括中立守軍；行軍中倒戈者於第二波參戰。
- **R5.3** 結算：每一方都減去「第二多那一方」的人數，歸零者覆滅。交火後最多只剩一方。
- **R5.4** 損失分攤：聯手的損失依成員開戰時的人數比例分攤（捨去小數）；剩餘的零頭從帶頭者開始、再依加入順序，每人輪流多扛 1 人。
- **R5.5** 戰功：由交火後存活的玩家方取得（消滅中立守軍，或因倒戈引發的交火，不給戰功）。對每個覆滅的敵對玩家方，戰功＝〔戰功係數〕× 該方人數 × min(1, 該方人數 ÷ 我方人數)，人數以開戰時計算，以 0.01 分為單位。聯手取得的戰功依成員人數比例分配。
- **R5.6** 主城防禦：原主持有並防守自己的主城時，其一方戰力為〔主城防禦加成〕。此加成不適用時，才套用關隘（R2.11）或要塞（R2.13）的加成。

### R6 情報與密線

- **R6.1** 視野依名詞表定義，盟友共用（R4.1）。行軍中的人馬不提供視野（R3.3）。已淘汰的玩家可看見全圖。
- **R6.2** 誰看得到什麼：

  | 範圍 | 看得到的資訊 |
  |---|---|
  | 全場 | 城池歸屬、積分榜、被盯上與倒戈曝光者的人馬位置、誰正在和誰通密線、每人手牌張數、有人使用了卡片、玩家淘汰 |
  | 視野內 | 各城人數與中立守軍、聯手組成、出發（出發城與人數）、交火、倒戈 |
  | 只有自己 | 行軍目的地、密線內容、自己的手牌種類 |

- **R6.4** 密線：同一時間只能通一條。對方空閒就立即接通，否則顯示忙線。任一方都可以隨時掛斷；〔閒置時間〕內沒有人發言則自動掛斷。
- **R6.5** 快捷短句：除了自由輸入文字，也可以送出快捷短句（「一起打〔城池〕」「我要去〔城池〕」「別碰〔城池〕」「你要去哪？」）。
- **R6.6** 情報卡：手牌上限〔手牌上限〕，每次奪城獲得 1 張（R2.2），使用一次即失效。
  - **監視（斥候）**：選擇一座城池，該城與相鄰城池在〔監視時間〕內對你可見；期間從這些城池出發的行軍，目的地也對你可見。
  - **監聽（細作）**：選擇兩位玩家，在〔監聽時間〕內看得到他們之間的密線。被監聽的兩人各自有〔雜音機率〕看到「線路有雜音」。

### R7 每拍的處理順序

- **R7.1** 遊戲以拍推進。玩家下的指令在〔指令延遲〕拍後生效。
- **R7.2** 每一拍依序處理：
  1. 指令：允許名單 → 倒戈 → 同城加入 → 密線 → 用卡 → 出發
  2. 抵達：揭曉、主城保護擋回（R2.10）、合併、加入、行軍倒戈生效、揭曉失敗的返回
  3. 交火：兩波立即結算（含中立守軍與行軍中倒戈者）
  4. 經濟與狀態：即時奪城（含情報卡）、產兵、得分、淘汰檢查
- **R7.3** 同一步驟中的多個事件，依玩家編號由小到大處理。
- **R7.4** 離線：自 server 宣告的那一拍起，離線玩家的指令視為空白，人馬原地不動；行軍中的人馬依 R3.5 返回出發城。
- **R7.5** 回歸：重新連線的玩家，自 server 宣告的回歸拍起，指令重新計入。

---

## 四、參數

兩種預設規則相同，只有時間長短不同：**縮短版**（5 分鐘，server 預設）與**標準版**（15 分鐘，`zh-server --standard`）。引擎載入時把所有秒數換算為拍數（秒 ÷〔拍長〕），規則與程式內部只使用拍數。兩種預設也存放於 `params/short.txt` 與 `params/standard.txt`。

### 遊戲參數

| 參數 | 標準版 | 縮短版 | 規則 |
|---|---|---|---|
| 人數 | 2–8 | 2–8 | R1.1 |
| 開局人數 | 6 | 6 | R1.2 |
| 中立守軍數 | 4 | 4 | R1.2、R2.1 |
| 局長 | 15 分鐘 | 5 分鐘 | R1.3 |
| 收網時間 | 最後 3 分鐘 | 最後 1.5 分鐘 | R1.3 |
| 收網倍率 | 2 | 2 | R1.3 |
| 城池分 | 每秒 1 分 | 每秒 1 分 | R2.4 |
| 城池產兵間隔 | 6 秒 | 6 秒 | R2.9 |
| 單城駐軍上限 | 20 | 20 | R2.9 |
| 單城產兵倍率 | 2 | 2 | R2.9 |
| 主城保護時間 | 開局 60 秒 | 開局 60 秒 | R2.10 |
| 關隘防禦加成 | 150% | 150% | R2.11 |
| 重鎮守軍數 | 8 | 8 | R2.12 |
| 重鎮得分倍率 | 3 | 3 | R2.12 |
| 重鎮產兵倍率 | 2 | 2 | R2.12 |
| 兵營駐軍上限 | 40 | 40 | R2.13 |
| 要塞防禦加成 | 125% | 125% | R2.13 |
| 富庶得分倍率 | 2 | 2 | R2.13 |
| 富庶守軍數 | 6 | 6 | R2.13 |
| 行軍時間 | 9 秒 | 9 秒 | R3.2 |
| 倒戈曝光時間 | 20 秒 | 15 秒 | R4.7 |
| 求盟時限 | 30 秒 | 30 秒 | R4.8 |
| 戰功係數 | 30 | 30 | R5.5 |
| 主城防禦加成 | 150% | 150% | R5.6 |
| 閒置時間 | 30 秒 | 30 秒 | R6.4 |
| 手牌上限 | 2 | 2 | R6.6 |
| 監視時間 | 20 秒 | 15 秒 | R6.6 |
| 監聽時間 | 60 秒 | 30 秒 | R6.6 |
| 雜音機率 | 50% | 50% | R6.6 |

### 網路參數

| 參數 | 數值 | 用於 |
|---|---|---|
| 拍長 | 0.25 秒 | 名詞表、5.2 |
| 指令延遲 | 2 拍 | R7.1、5.2 |
| 停頓回報 | 等待某位玩家超過 1.5 秒 | 5.7 |
| 斷線判定 | heartbeat 中斷 3 秒 | 5.7 |
| 比對間隔 | 每 20 拍（5 秒） | 5.8 |
| 開局倒數 | 3 秒（圖形版房主開啟開局導覽時為 33 秒，`zh-server --intro 30`） | 5.6 |
| 互連逾時 | 開局資料送出後 10 秒 | 5.6 |
| 延遲探測 | 每 1 秒 | 5.12 |
| server 計時週期 | 0.1 秒 | 5.11 |

---

## 五、架構

每台 client 都執行完整的遊戲。玩家每一拍交換指令，各自以同一套規則算出相同的結果，沒有任何一台擔任裁判。server 不決定勝負，負責開局、斷線仲裁、狀態比對、轉接情報卡，並保存整局的指令紀錄。

### 5.1 總覽

- **角色**：1 個 server、N 個 client（真人或電腦玩家，使用完全相同的協定），以及可選的觀戰程式。
- **兩個平面**：
  - **資料面（mesh）**：玩家兩兩直連，8 人最多 28 條 link，傳送拍子指令（`TICK_CMDS`）與密線（`LINE`）。
  - **控制面（星狀）**：每位玩家另有一條連到 server 的連線，傳送 `JOIN`、`GAME_SETUP`、`START`、`CMD_COPY`、`FINGERPRINT`、斷線處理、情報卡與 `RESULT`／`END`。
- **server 的職責**：配對（接受玩家加入、以電腦玩家補位、開局）、狀態比對（每 5 秒比對各台的世界 fingerprint）、仲裁（玩家斷線時統一決定他從哪一拍起離線），以及指令紀錄、情報卡轉接與重新連線。
- **傳輸**：全部使用 TCP，因為 lockstep 要求訊息不遺失、不亂序；每條連線都開啟 `TCP_NODELAY`。
- **Framing**：固定標頭（1 byte 種類、2 bytes 長度，網路位元組順序）加上內容。接收端依長度把訊息組完整後才處理，因為一次 `write` 或 `read` 不一定能傳完整個訊息。

| 流量 | 路徑 |
|---|---|
| 拍子指令 | 玩家 ↔ 玩家 |
| 密線內容 | 玩家 ↔ 玩家，只在通話雙方之間。**唯一例外**：監聽卡生效期間，被監聽的兩人會另外把密線複製一份給 server，由 server 轉給監聽者（5.5）。 |
| 開局、heartbeat、斷線、狀態比對、重新連線 | 玩家 ↔ server |
| 指令副本 | 玩家 → server（每拍一份；server 只保存、不計算） |
| 監視與監聽 | 玩家 → server → 玩家（server 擔任交換機） |

### 5.2 一拍的流程

1. 每拍〔拍長〕。玩家在第 t 拍下的指令排入第 t＋〔指令延遲〕拍執行。
2. 每一拍，每台 client 把排在第 t＋〔指令延遲〕拍的指令送給所有其他玩家；沒有指令時也送出空白清單。
3. 同一份內容另外送一份副本給 server。server 依拍保存，不等待、不計算，也不阻擋任何人推進。
4. client 收齊所有在線玩家第 t 拍的指令後，才依 R7.2 的順序計算第 t 拍。
5. 沒收齊就等待，狀態列顯示正在等誰；等待過久時依 5.7 處理。
6. 各台時鐘不需要完全一致：跑得快的 client 會在等待中自然與其他人對齊。

規則 R7 本來就以「每拍依序處理」撰寫，因此架構可以直接執行規則，不需要額外的機制。

### 5.3 指令

拍子指令格式：`tick u32 | n u8 | n × (op u8 + 欄位)`；多位元組欄位為大端序。

| Op | 指令 | 欄位 | 規則 |
|---|---|---|---|
| 0x01 | 出發 | 出發城 u8、人數 u16、出發編號 u16、承諾值[32] | R3.2、R3.5 |
| 0x02 | 揭曉 | 出發編號 u16、目的地 u8、隨機數[16]；在「出發拍＋行軍拍數－指令延遲」送出，恰好在抵達那一拍執行 | R3.5 |
| 0x03 | 結盟 | 對象玩家、城池（只決定訊息顯示位置） | R4.8 |
| 0x04 | 允許 | 加入／移除、玩家（准許只在對方求盟時有效） | R4.8 |
| 0x05 | 倒戈 | 無 | R4.7 |
| 0x07 | 密線 | 開啟／關閉、對象 | R6.4 |
| 0x08 | 用卡 | 無（刻意不含卡片種類） | R6.6 |

### 5.4 確保每台算出相同結果

- 只用整數：積分以 0.01 分為單位；比例計算先乘後除。
- 隨機只來自共同種子：開局時由 server 發送種子，引擎中所有隨機決定都使用固定演算法 splitmix64。禁止使用 `rand()`、浮點數、時鐘或指標位址。
- 情報卡種類例外：若由共同種子決定，每台都能算出別人的手牌。因此改由 server 以自己的亂數擲骰，只私下告知持有者。
- 平手一律依固定規則處理（R4.5、R7.3）。
- 狀態比對：以世界狀態的 fingerprint 確認所有 client 一致（5.8）。fingerprint 是公開狀態依固定順序序列化後的雜湊，涵蓋同盟、亂數狀態、離線與淘汰旗標、倒戈曝光與行軍。
- 傳輸格式**或引擎行為**有任何改變都要遞增 `PROTO_VERSION`；server 會拒絕版本不同的 client。

### 5.5 戰爭迷霧與祕密

原則：計算需要的資料，每台都有；計算還用不到的祕密，就真正隱藏。

| 資訊 | 處理方式 | 修改過的 client 看得到嗎 |
|---|---|---|
| 人馬位置、聯手、中立守軍 | 每台都有，畫面只畫視野內的部分 | 看得到（顯示層迷霧，前提是 client 未被修改） |
| 行軍目的地 | 出發時只送出承諾值 SHA-256(目的地 ‖ 隨機數 ‖ 出發編號)，抵達那一拍揭曉，每台各自驗證 | 看不到 |
| 密線內容 | 通話雙方直接傳送 | 看不到（被監聽時另有一份經 server 給監聽者） |
| 手牌種類 | 由 server 擲骰後私下告知持有者 | 看不到 |

位置迷霧只能做到顯示層：每台都要計算全場的交火，就必須持有全場的資料。這是採用去中心化架構所接受的代價（見第七節）。

**監視的流程**

1. 使用者在拍子指令中送出「用卡」（不含種類），並私下告訴 server：監視、哪一座城。
2. 城池可見：資料原本就在使用者的 client 中，直接畫出即可。
3. 目的地：server 通知其他 client「這些城池被監視到第 T 拍」（不說明監視者是誰）。各 client 把期間內從這些城池出發、仍在行軍中的自己人馬的目的地與隨機數交給 server；server 以承諾值驗證後轉給監視者。

**監聽的流程**

1. 使用者私下告訴 server：監聽、玩家 A 與 B。
2. server 私下通知 A、B 的 client：到第 T 拍為止，把兩人之間的密線複製一份給 server，由 server 轉給監聽者。這是密線經過 server 的唯一情況。
3. server 替 A、B 各擲一次骰，決定是否在他們的畫面顯示「線路有雜音」。

### 5.6 開局

1. client 先開一個 port 等待其他玩家連入，再連上 server 送出 `JOIN`（協定版本、名稱、自己的 port）。
2. 人數達到〔人數〕或房主下令開局時，server 以 `fork`＋`exec` 啟動電腦玩家補滿空位。
3. server 向每人送出 `GAME_SETUP`：玩家編號、地圖、參數、共同種子，以及所有玩家的位址與 port（位址為 server 看到的來源 IP）。
4. 互連：編號小者主動連線到編號大者，連上後先送 `HELLO`（編號與互連輪次）。連不上時每 2 秒重試；連線狀況改變時向 server 回報 `MESH_STATUS`（已和誰連上）。
5. 全部連上後回報 `MESH_DONE`。全員完成後 server 送出 `START`，〔開局倒數〕後即為第 0 拍。最前面〔指令延遲〕拍沒有人下過指令，一律視為空白。
6. server 從開局起記錄種子、參數、地圖內容、位址表，以及之後每一拍的指令副本。
7. 互連逾時：開局資料送出後〔互連逾時〕內未全員完成（或有人在互連中離開）時，server 依互連回報找出無法連線的玩家：反覆移除缺少最多條連線的人（雙方都回報才算連上；同數時移除編號大者），直到其餘玩家兩兩相連。被移除者收到 `REFUSED` 與原因，座位由電腦玩家接手（沿用原編號）。server 將互連輪次加一並重發開局資料；座位不變的玩家之間的連線保留，其餘重新連線，舊輪次的 `HELLO`／`MESH_DONE` 一律忽略。連續三輪失敗則取消這局。

### 5.7 斷線

**問題**：X 斷線前，可能已把第 t 拍的指令送給 A，卻還沒送到 C。A 已用這筆指令算完第 t 拍，C 卻永遠等不到。若直接宣告「X 從第 t 拍起離線」，A 與 C 將從此算出不同的世界。這是典型的**部分送達**（partial delivery）問題。

**處理方式**

1. 有玩家等待 X 超過〔停頓回報〕時，向 server 送出 `STALL_REPORT`。
2. server 確認 X 的 heartbeat 已中斷超過〔斷線判定〕（或 X 的連線已關閉）後，向所有人送出 `CMD_QUERY`：你手上有 X 哪幾拍的指令？
3. 玩家以 `CMD_INVENTORY` 回覆。server 將回覆與自己的紀錄合併（同一拍的內容必定相同，因為都是 X 送的），找出有人收到的最後一拍 L。
4. server 送出 `OFFLINE`：把缺少的指令補給缺的人，並宣告 X 從第 L＋1 拍起離線。
5. 之後依 R7.4 處理 X 的人馬。

**只斷一條 link（備援 relay）**：X 與 server 之間正常，但 A 收不到 X 的指令時，A 照樣送出 `STALL_REPORT`。server 看到 X 最近 1.5 秒內有 heartbeat，就判定只是 A–X 這條 link 中斷：先把 X 從卡住那拍起的指令副本轉給 A，之後每收到 X 的新副本也立即轉給 A（`RELAY`），直到對局結束。X 那端也會回報 A，因此兩個方向都改經 server。這是資料面唯一會經過 server 的情況，而且只限於這條 link。轉送的指令與直連收到的完全相同，重複的只保留第一份。若 X 其實已經斷線，heartbeat 逾時後依上述一般程序處理，轉送也隨之停止。

**重新連線（rejoin）**

1. X 以相同名稱重新加入。server 發現該名稱對應一個已離線的座位，把座位交給新連線（狀態為「回歸中」）。
2. server 送出歡迎訊息（`REJOIN`，自第 0 拍）、開局資料、X 仍持有的情報卡，以及自第 0 拍起的完整指令紀錄（`CMD_LOG`，每段最多 64 KB）。追趕期間新記錄的指令也會一併轉送。
3. X 以自己的引擎重播紀錄追上進度，送出 `REJOIN_READY`。
4. server 選定回歸拍 R＝最新已記錄的拍＋1＋3 秒，寫入紀錄，並向所有人宣告 `REJOIN{X, R, 位址, port}`。
5. 每一對玩家中編號小者重新連線到 X，並補送直連建立前送出的指令。從 R 起，每台 client 重新計入 X 的指令（R7.5）。
6. 例外情況：追趕期間再次斷線，座位直接回到離線；回歸後再次斷線，依一般程序處理，離線拍不早於 R；名稱仍在線上、名稱不屬於本局，或距離結束不到約 10 秒時，拒絕重新連線。

**server 斷線**：遊戲照常進行，因為遊戲指令本來就不經過 server；只有斷線處理、情報卡、狀態比對與指令紀錄會暫停。

### 5.8 狀態比對與 resync

- 每〔比對間隔〕，每台 client 把公開的世界狀態（不含手牌種類、目的地等私人資料）算成 fingerprint 送給 server。
- server 進行比對：全部一致則無事；不一致時向所有人送出 `DESYNC`，並記錄是哪一拍、哪些 client 不同。
- **Resync**：少數派從多數派取得完整的世界，覆蓋自己的狀態；分不出多數時，server 以指令紀錄重播到該拍（使用與 client 相同的規則引擎），判斷誰算錯。
  1. 每台 client 在送出 fingerprint 時保留一份當時的世界（最近 4 份），並保留最近 64 拍的輸入。
  2. server 決定正確的 fingerprint（得票唯一最多者；平手時重播紀錄），向一位 fingerprint 正確的 client 送出 `WORLD_REQ`。
  3. 該 client 回覆 `WORLD_DUMP`（固定欄位順序、大端序，不依賴編譯器的 struct 排列）。server 確認其 fingerprint 正確後，以 `RESYNC` 轉給每一位少數派。
  4. 少數派在兩拍之間換上這份世界，以保留的輸入重算之後的拍並繼續推進；狀態列恢復為「一致」。
  5. 同一時間只進行一次 resync；之後若仍有不一致，再進行一次。

### 5.9 訊息種類

種類編號分段：`0x01–0x1F` 玩家 → server、`0x20–0x3F` server → 玩家、`0x40–0x4F` 玩家 ↔ 玩家。名稱與 `src/net/proto.h` 一致。

| 方向 | 訊息 | 內容 | 名稱 |
|---|---|---|---|
| 玩家 → server | 加入 | 協定版本、名稱、P2P port | `MSG_JOIN` |
| 玩家 → server | 互連完成 | 互連輪次 | `MSG_MESH_DONE` |
| 玩家 ↔ server | Heartbeat | 送出時間（server 原樣回送以量測延遲） | `MSG_HEARTBEAT` |
| 玩家 → server | 停頓回報 | 對象、卡住的拍 | `MSG_STALL_REPORT` |
| 玩家 → server | 指令清單 | 對象、持有的指令 | `MSG_CMD_INVENTORY` |
| 玩家 → server | 世界 fingerprint | 拍、fingerprint | `MSG_FINGERPRINT` |
| 玩家 → server | 用卡內容 | 種類、目標 | `MSG_CARD_USE` |
| 玩家 → server | 領取情報卡 | 拍、奪下的城池 | `MSG_FILE_TAKEN` |
| 玩家 → server | 目的地交付 | 出發編號、目的地、隨機數 | `MSG_DEST_DELIVER` |
| 玩家 → server | 密線副本 | 訊息（只在被監聽時） | `MSG_LINE_COPY` |
| 玩家 → server | 結果回報 | 最終 fingerprint | `MSG_RESULT` |
| 玩家 → server | 指令副本 | 拍、指令清單（與拍子指令相同） | `MSG_CMD_COPY` |
| 玩家 → server | 回歸完成 | 無 | `MSG_REJOIN_READY` |
| 玩家 → server | 互連進度 | 互連輪次、已連上的玩家 | `MSG_MESH_STATUS` |
| 玩家 → server | 世界內容 | 拍、該拍的世界（回應索取） | `MSG_WORLD_DUMP` |
| 玩家 → server | 選擇勢力 | 想要的開局主城 | `MSG_PICK_NATION` |
| 觀戰程式 → server | 觀戰 | 協定版本（之後只送 heartbeat） | `MSG_SPECTATE` |
| server → 玩家 | 開局資料 | 編號、地圖、參數、種子、位址表 | `MSG_GAME_SETUP` |
| server → 玩家 | 開始 | 倒數 | `MSG_START` |
| server → 玩家 | 指令詢問 | 對象 | `MSG_CMD_QUERY` |
| server → 玩家 | 離線宣告 | 對象、起始拍、補發的指令 | `MSG_OFFLINE` |
| server → 玩家 | 卡片種類 | 種類 | `MSG_CARD_KIND` |
| server → 玩家 | 監視通知 | 城池、期限（不含監視者） | `MSG_WATCH_NOTICE` |
| server → 玩家 | 監視結果 | 出發編號、目的地 | `MSG_WATCH_RESULT` |
| server → 玩家 | 監聽開始／結束 | 對象、期限 | `MSG_TAP_BEGIN`／`MSG_TAP_END` |
| server → 玩家 | 監聽內容 | 訊息 | `MSG_TAP_CONTENT` |
| server → 玩家 | 雜音 | 無 | `MSG_NOISE` |
| server → 玩家 | 比對失敗 | 拍、不一致的玩家 | `MSG_DESYNC` |
| server → 玩家 | 結束 | AGREE（所有最終 fingerprint 一致）或 DISAGREE | `MSG_END` |
| server → 玩家 | 指令紀錄 | 自第 0 拍起的指令，分段傳送 | `MSG_CMD_LOG` |
| server → 玩家 | 回歸歡迎／宣告 | 對象、回歸拍、位址、port | `MSG_REJOIN` |
| server → 玩家 | 大廳名單 | 座位數、時長、地圖與人數上限、已加入的名稱與所選勢力 | `MSG_LOBBY` |
| server → 玩家 | 拒絕 | 原因（直接顯示給玩家）；之後關閉連線 | `MSG_REFUSED` |
| server → 玩家 | 備援 relay | 對象、其拍子指令（只在單一 link 中斷時） | `MSG_RELAY` |
| server → 玩家 | 索取世界 | 拍（比對失敗後，送給 fingerprint 正確的 client） | `MSG_WORLD_REQ` |
| server → 玩家 | Resync | 拍、正確的世界（送給 fingerprint 錯誤的 client） | `MSG_RESYNC` |
| 玩家 ↔ 玩家 | 互報編號 | 編號、互連輪次 | `MSG_HELLO` |
| 玩家 ↔ 玩家 | 延遲探測／回應 | 送出時間 | `MSG_PING`／`MSG_PONG` |
| 玩家 ↔ 玩家 | 拍子指令 | 拍、指令清單（5.3） | `MSG_TICK_CMDS` |
| 玩家 ↔ 玩家 | 密線 | 文字或快捷短句 | `MSG_LINE` |

觀戰程式從 server 收到：開局資料（不含位址）、指令紀錄（連上時補到目前，之後每筆即時轉送）與結束訊息。

### 5.10 狀態機

表中「異常」表示這個狀態不應收到該訊息：忽略並寫入紀錄，絕不讓程式當掉。「—」表示不會發生。

**server**：等待玩家 → 互連中 → 進行中 → 結算。每個座位另有子狀態：正常 → 疑似斷線 → 斷線處理中 → 已離線 → 回歸中 → 正常；疑似斷線可以回到正常。

| 訊息／事件 | 等待玩家 | 互連中 | 進行中 | 結算 |
|---|---|---|---|---|
| 加入 | 登記；人滿則補電腦玩家、送開局資料，轉「互連中」；否則廣播大廳名單 | 補位中則坐進空位，否則拒絕 | 名稱對應已離線座位則開始重新連線（5.7），否則拒絕 | 拒絕 |
| 房主開局 | 補電腦玩家、送開局資料，轉「互連中」 | 忽略 | 忽略 | 忽略 |
| 互連完成 | 異常 | 記錄；全員完成則送 `START`，轉「進行中」 | 忽略 | 忽略 |
| 互連進度 | 異常 | 記錄（只收本輪） | 異常 | 異常 |
| 互連逾時（計時 thread） | — | 移除連不上的人、補電腦玩家、輪次加一、重發開局資料 | — | — |
| Heartbeat | 更新 | 更新 | 更新；疑似斷線者恢復正常 | 忽略 |
| 停頓回報 | 異常 | 異常 | 對象 heartbeat 正常：開始備援 relay；否則標記對象為疑似斷線 | 忽略 |
| Heartbeat 逾時（計時 thread） | 移除該玩家 | 視同互連逾時 | 標記為斷線處理中，送 `CMD_QUERY` | 忽略 |
| 指令清單 | 異常 | 異常 | 合併；全員回覆後送 `OFFLINE` | 忽略 |
| 世界 fingerprint | 異常 | 異常 | 比對；不一致則送 `DESYNC`，並向正確的一方索取世界 | 忽略 |
| 世界內容 | 異常 | 異常 | fingerprint 相符則轉給少數派（resync） | 忽略 |
| 指令副本 | 異常 | 異常 | 依拍存入紀錄；有人回歸中則轉送給他 | 忽略 |
| 用卡內容、領取情報卡、目的地交付、密線副本 | 異常 | 異常 | 依 5.5 處理 | 忽略 |
| 回歸完成 | 異常 | 異常 | 決定回歸拍並向全員宣告（5.7） | 忽略 |
| 結果回報 | 異常 | 異常 | 記錄；所有在線玩家都回報後送 `END`：**全部一致才是 AGREE，任何一台不同即為 DISAGREE**；轉「結算」 | 記錄 |
| 連線中斷 | 移除該玩家並廣播大廳名單 | 視同互連逾時 | 視同 heartbeat 逾時 | 忽略 |

**client**：連線中 → 等待開局 → 互連中 → 待命 → 進行中（內部分為「推進」與「等待指令」）→ 結算。

| 訊息／事件 | 等待開局 | 互連中 | 待命 | 進行中 | 結算 |
|---|---|---|---|---|---|
| 開局資料 | 儲存、開始互連，轉「互連中」 | 重新互連（座位不變的連線保留） | 重新互連，回「互連中」 | 異常 | 忽略 |
| 大廳名單 | 更新大廳畫面 | 異常 | 異常 | 異常 | 異常 |
| 拒絕 | 顯示原因後結束（圖形版回到開始畫面） | 同左 | 同左 | 顯示原因 | 忽略 |
| 互報編號 | 暫存 | 本輪：登記，連齊則送 `MESH_DONE`，轉「待命」；較新輪次暫存；較舊輪次關閉 | 異常 | 異常（回歸後的重新互連除外） | 忽略 |
| 開始 | 異常 | 異常 | 設定第 0 拍，轉「進行中」 | 忽略 | 忽略 |
| 回歸歡迎 | 接收開局資料與紀錄，重播追趕，轉「進行中」 | 異常 | 異常 | 異常 | 忽略 |
| 拍子指令 | 異常 | 暫存 | 暫存 | 存入該拍，收齊則推進；拍數超出合理範圍為異常 | 忽略 |
| 拍子計時（本地） | — | — | — | 送出本拍指令；收齊則推進，否則轉「等待指令」 | — |
| 等待逾時（本地） | — | — | — | 送 `STALL_REPORT` | — |
| 指令詢問 | 異常 | 異常 | 異常 | 回覆 `CMD_INVENTORY` | 忽略 |
| 離線宣告 | 異常 | 異常 | 異常 | 補入缺少的指令、標記離線，繼續推進 | 忽略 |
| 回歸宣告 | 異常 | 異常 | 異常 | 編號小者重新連線並補送指令；自回歸拍起計入 | 忽略 |
| 密線 | 異常 | 異常 | 異常 | 正與對方通話則顯示，否則丟棄 | 忽略 |
| 監視通知、監聽開始／結束 | 異常 | 異常 | 異常 | 依 5.5 配合 | 忽略 |
| 卡片種類、監視結果、監聽內容、雜音 | 異常 | 異常 | 異常 | 更新手牌或畫面 | 忽略 |
| 比對失敗 | 異常 | 異常 | 異常 | 提示並寫入紀錄 | 忽略 |
| 備援 relay | 異常 | 異常 | 異常 | 與直連收到的拍子指令同樣存入；狀態列標示該玩家經由轉送 | 忽略 |
| 索取世界 | 異常 | 異常 | 異常 | 回送保留的該拍世界 | 忽略 |
| Resync | 異常 | 異常 | 異常 | 在兩拍之間換上世界並重算之後的拍 | 忽略 |
| 局長到（本地） | — | — | — | 送 `RESULT`，轉「結算」 | — |
| 結束 | 異常 | 異常 | 異常 | 顯示排名與 AGREE／DISAGREE，轉「結算」 | 顯示排名 |
| 某位玩家連線中斷 | — | 等待 server 重新安排 | 等待 server 重新安排 | 照常等待，交由 5.7 處理 | 忽略 |
| server 連線中斷 | 結束程式 | 結束程式 | 結束程式 | 遊戲照常進行，停用斷線處理、情報卡與狀態比對 | 忽略 |

「連線中」狀態只負責連上 server、送出 `JOIN` 並轉入「等待開局」；連不上時重試。

### 5.11 Thread

**client：三條 thread**

- **網路**：以一個 `select` 迴圈同時監看 server 連線、所有玩家連線與等待連入的 socket；收到完整訊息後放入佇列。
- **拍子**：計時、送出本拍指令，收齊所有指令後推進世界。
- **介面（main thread）**：讀取輸入、組成指令並繪製畫面（ncurses 或 raylib；macOS 規定視窗必須在 main thread）。

三條 thread 以 mutex 保護共用的世界狀態、指令暫存與訊息佇列。輸入與繪圖絕不能卡住網路；等待其他玩家的指令時，畫面與密線也必須保持可用。

**server：三條 thread**

- **連線（main thread）**：一個 `select` 迴圈監看所有連線、stdin 與計時 thread 的 pipe。只有這條 thread 會修改對局狀態，因此不需要鎖。
- **計時**：每〔server 計時週期〕寫入一個 byte 到 pipe（self-pipe 模式）；連線 thread 收到後處理 heartbeat 逾時、對局結束與回收電腦玩家程序。
- **紀錄**：把指令副本依拍寫入檔案；與連線 thread 以佇列交接，寫檔再慢也不會卡住連線。

電腦玩家是獨立的程式，由 server 以 `fork`＋`exec` 啟動。

### 5.12 開發與展示工具

- **電腦玩家**：獨立的程式，使用與真人完全相同的協定，只替換決策層（`decide()`）。一台電腦即可同時執行 8 個進行測試。
- **LLM 玩家**：`zh-client --bot --llm`，或以 `zh-server --llm-bots N` 讓前 N 個電腦玩家改由 LLM 操作。每 8 秒把該玩家自己的視角（經 `make_view` 套用迷霧）、積分、同盟與最近的密線對話寫成文字，交給 `tools/llm_call.sh` 以結構化輸出呼叫 Claude API，回覆的每一行是一個動作。動作與真人輸入走同一個指令佇列，因此不會造成不同步；呼叫失敗時由內建電腦玩家代打，直到下一次成功。
- **指令紀錄與重播**：server 把種子、參數、地圖內容與每一拍的指令（含離線與回歸標記）存成 `.zhlog`；`zh-replay` 能完整重現對局並驗證最終 fingerprint，可用來重現 bug，也能隨時展示預錄的衝突情境。圖形版結算畫面可直接重播剛結束的對局。
- **網路狀態列**：顯示目前的拍、正在等待誰、直連數、server 延遲、比對結果，以及每位玩家的來回延遲。玩家之間的延遲以每〔延遲探測〕在每條 link 送出 `PING`、量測回送的 `PONG` 取得；server 延遲則以回送的 heartbeat 量測。
- **觀戰程式**：`zh-replay --watch HOST`（圖形版 `zh-replay-gui --watch HOST`）從 server 接收即時指令紀錄，不送指令，也不加入玩家之間的連線，畫面沒有迷霧。由於不送指令，沒有人需要等它；它只推進到每位玩家的指令都到齊的拍，判斷方式與 client 相同。可在對局中途連上。`--check` 以無畫面方式跟到結束並輸出最終 fingerprint。
- **平衡模擬 `zh-sim`**：電腦玩家直接透過引擎打上千局（隨機分配座位），統計各座位與各玩家編號的勝率、交火次數與戰功比例（見 [balance.md](balance.md)）。
- **參數沙盒 `zh-lab`**：單一程式執行引擎，附即時調整的參數面板。
- **介面**：ncurses 與 raylib，兩者都透過同一個 `ui.h` 介面邊界接上。

### 5.13 衝突情境

| 情境 | 衝突在哪裡 | 如何解決 |
|---|---|---|
| 兩方在同一拍抵達同一座城 | 雙方都以為自己先到 | 同一拍抵達一律交火，中立守軍也算一方（R3.6、R5） |
| 在抵達那一拍倒戈 | 倒戈與抵達誰先 | 指令先於抵達處理（R7.2）；晚一拍就來不及 |
| 盟友在行軍中倒戈 | 倒戈與攻城交火誰先 | 倒戈者不參加第一波，在同一拍的第二波與存活方交火（R4.7、R5.2） |
| 撤銷允許與抵達加入 | 名單變更與抵達誰先 | 先處理名單，加入失敗並直接交火（R3.6） |
| 部分送達的斷線 | 有人收到 X 最後的指令、有人沒有 | 指令詢問 → 補齊缺漏 → 統一離線的起始拍（5.7） |
| 回歸後再次斷線 | 離線與回歸落在同一拍 | 同拍互相抵銷；再次離線的拍不早於回歸拍（R7.5、5.7） |
| 有 client 算錯 | 各台的世界不一致 | 狀態比對與 resync（5.8） |

以上情境都有對應的單元測試或整合測試。

### 5.14 備選架構：server 權威＋client 預測

在這個模型中，server 是最終的裁決者；每台 client 執行同一套規則先在本地預測，若與 server 的結果不同就倒回重算。所有流量都經過 server，除錯也較容易，但 server 會成為中央裁判。我們選擇 deterministic lockstep，因為它讓結果去中心化，也符合以「每拍依序處理」撰寫的規則。

| | Lockstep（採用） | server 權威＋預測 |
|---|---|---|
| 誰計算結果 | 每台 client，沒有裁判 | server 裁決，client 預測 |
| 連線數 | client 之間 28 條＋server 8 條 | server 8 條 |
| race condition 出現在哪裡 | 8 台必須各自得出相同結果 | 預測錯誤的 client 被拉回重算 |
| 戰爭迷霧 | 位置只能做到顯示層 | 全部都能真正隱藏 |
| 有人網路較慢 | 全場等待 | 只有他的指令晚到 |
| 主要難點 | 每台計算完全一致、部分送達 | 狀態歷史與倒回重算 |
| 除錯 | 較難：錯誤可能出在任何一台 | 較易：server 是唯一標準 |

### 5.15 訊息流程

流程圖與英文版相同，見 [5.15 Message flow](#515-message-flow)。`═══▶` 為資料面（玩家 ↔ 玩家），`───▶` 為控制面（玩家 ↔ server）。

### 5.16 實作說明

引擎是只依輸入計算的純函式，由 client、server 的仲裁、重播工具、觀戰程式、平衡模擬與電腦玩家共用（介面宣告見英文版 5.16）。

- 引擎不使用浮點數、時鐘、`rand()` 或 `malloc`；`World` 由固定大小的陣列組成，可以整塊複製或比較。`engine_step` 開頭以 `engine_cmd_valid` 過濾每一筆指令，錯誤或遭修改的 client 送出的異常輸入會在每台以相同方式被丟棄，不會造成分歧。
- 介面只透過 `make_view()` 讀取世界，迷霧只實作在一個地方。
- client 只有一個送出出口（直連或 relay）；鍵盤、電腦玩家、LLM 與重播都推入同一個指令佇列，拍子 thread 絕不等待 LLM。
- 拍子 thread 每拍發布一份 `World` 副本，介面只在 main thread 讀取這份副本。
- 每台 client 保留最近 64 拍自己送出的指令，供指令詢問（5.7）與備援 relay 使用。
- 指令紀錄的開頭保存 `PROTO_VERSION`、所有參數與完整的地圖內容（而非檔名），舊紀錄因此仍能重播。
- 地圖為文字檔：`node` 行定義城池的編號、種類、座標與名稱，`edge` 行定義道路；選用的行可加入特產、依人數的平衡調整、勢力，以及圖形版用的河流、山脈、海洋與地名標示。對稱地圖由 `tools/gen_maps.py` 產生。

---

## 六、實作狀態

| 項目 | 規格 | 狀態 |
|---|---|---|
| 規則 R1–R7 | 第三節 | 完成（`src/core/engine.c`；單元測試涵蓋 5.13 的衝突情境） |
| Lockstep、承諾後揭曉、戰爭迷霧 | 5.2–5.5 | 完成 |
| 開局與互連，含互連逾時與電腦玩家補位 | 5.6 | 完成（整合測試 `mesh`） |
| 部分送達的斷線處理 | 5.7 | 完成（整合測試：強制結束、兩人同時斷線、凍結、部分送達） |
| 重新連線 | 5.7、R7.5 | 完成（回歸者補收進行中的監視與監聽；被拒絕時看得到原因） |
| 備援 relay | 5.7 | 完成（整合測試 `relay`） |
| 狀態比對與 resync | 5.8 | 完成（整合測試 `resync4`、`resync2`） |
| 情報卡 | R6.6、5.5 | 完成 |
| 狀態機與 thread | 5.10、5.11 | 完成（server 與 client 各三條 thread） |
| 重播 | 5.12 | 完成（`zh-replay`、`zh-replay-gui`、client 內重播） |
| 網路狀態列 | 5.12 | 完成（拍、等待對象、直連、server 延遲、比對結果、每位玩家延遲） |
| 觀戰程式 | 5.12 | 完成（整合測試 `spectate` 確認觀戰端算出相同 fingerprint） |
| 淘汰與提前結束 | R1.4、R1.5 | 完成 |
| 地圖 | 5.16 | 2 至 8 人的對稱地圖（含關隘、重鎮與特產），以及四張歷史地圖（見 [balance.md](balance.md)） |
| 圖形介面 | — | 完成（raylib：大廳、設定、音效、開局導覽、結算與重播） |
| LLM 玩家 | 5.12 | 完成（整合測試 `llm` 使用替代回覆） |
| 平衡模擬與參數沙盒 | 5.12 | 完成（`zh-sim`、`zh-lab`） |

已知限制：位置迷霧只在顯示層生效（5.5）；重新連線只以名稱識別玩家；區網對戰需要 client 能接受連入。

---

## 七、設計決策

| 決策 | 考慮過的方案 | 理由 |
|---|---|---|
| 即時制而非回合制 | 同時揭曉的回合制 | 同時揭曉等於把衝突設計掉；即時制自然產生 client 之間的衝突，必須由架構解決 |
| 以看得見的聯手取代抽象的支援 | 相鄰支援戰力 +1 | 支援太抽象；聯手看得見，也解決盟友同時抵達的問題，倒戈更有戲劇性 |
| 消耗制交火 | 人多的一方直接獲勝 | 消耗制讓「你先消耗、我再收割」有意義，也留下背叛的空間 |
| 戰功乘上 min(1, 敵方 ÷ 我方) | 只計算消滅人數並另加特例 | 以多打少拿不到分；以一條通則取代特例 |
| 部分迷霧加上被盯上 | 全部公開或全部隱藏 | 全公開就沒有說謊的空間；全迷霧則看不出背叛與領先者 |
| 兩層迷霧：位置為顯示層；目的地、密線、手牌真正隱藏 | server 依視野分送；區域主人交換位置 | 負責計算的一方必須知道資料；去中心化設計接受位置迷霧無法防範被修改的 client |
| Deterministic lockstep（資料面 P2P mesh、控制面星狀） | server 權威；區域主人裁決 | 結果去中心化，最簡單且正確地對應依拍排序的規則（見 5.14） |
| TCP 全互連 | UDP；所有訊息經 server 轉送 | lockstep 需要可靠且有序的傳輸；全部經 server 轉送會讓遊戲淪為訊息管道 |
| server 保存每拍指令的副本 | server 只做控制；server 當裁判 | 紀錄是斷線仲裁、重新連線、觀戰、relay 與 resync 的依據，而 server 仍不在指令的必經路徑上 |
| 情報卡種類由 server 擲骰 | 由共同種子決定 | 共同種子會讓每台都算得出別人的手牌 |
| 文字密線 | 語音 | 文字讓 LLM 玩家也能參與談判 |
| 獨立的計時 thread 搭配 self-pipe | 在 `select` 逾時中計時 | 時鐘獨立，狀態仍只由一條 thread 修改 |
| 所有最終 fingerprint 一致才算 AGREE | 多數一致 | 在 lockstep 下任何差異都代表 bug，必須被看見 |
| 城池節點圖與淘汰制 | 方格地圖、拾取物件、沒有淘汰 | 畫面資訊較少；奪城即時，獎勵集中在城池；淘汰為收網增加壓力 |
| 關隘、重鎮與特產；每人約 3 座城 | 每座城都相同；道路長短不同 | 創造值得防守或爭奪的地點；不採用道路長短，因為抵達時間會洩漏保密的目的地 |
| 求盟由對方回應 | 事先設定允許名單；跳出對話框 | 有人來求才需要回應；不跳出對話框，避免擋住即時畫面 |
| 全圖有效、具遞移性的同盟，勝負各自計算 | 只在單一城池有效的結盟；共享勝利 | 直覺且不需記錄個別盟約；各自計算勝負保留了倒戈的動機 |
| 遠征為自動分段行軍 | 一次到位的長距離移動；由引擎判斷路線 | 每一段都是普通行軍，保密規則、引擎與協定都不需更動 |

---

## 八、參考資料

**架構**

- Paul Bettner、Mark Terrano，*1500 Archers on a 28.8: Network Programming in Age of Empires and Beyond*，GDC 2001。每台電腦執行相同的模擬、只交換指令；指令排在兩個回合之後執行；玩家之間全互連；以檢查碼偵測不同步；錄下的對局可以完整重播。文中指出指令延遲低於 250 ms 玩家不會察覺、500 ms 以內仍可接受，且延遲穩定比延遲低更重要；據此本作採用 0.25 秒一拍、0.5 秒指令延遲。文中也承認在本機揭露隱藏資訊仍有可能，與本作的顯示層迷霧相同。（他們使用 UDP 並自行處理順序；本作在區網上使用 TCP。）
- Glenn Fiedler，*Deterministic Lockstep*，Gaffer On Games：只傳送輸入、不傳送狀態；難處在於讓計算完全一致；使用 TCP 時，延遲或掉封包會使模擬停下等待。
- Glenn Fiedler，*What Every Programmer Needs To Know About Game Networking*：點對點 lockstep 的由來，以及它為何至今仍適合即時戰略遊戲。

**遊戲設計**

- *Diplomacy*（Allan B. Calhamer）：結盟、背叛、沒有強制力的約定。
- *Speak*（Steam app 4628160，試玩版）：私下談判、密謀、短局。
- *Subterfuge*：行軍需要時間的即時外交。
- 方法：系統化設計、MDA 框架（Hunicke、LeBlanc、Zubek）、設計支柱、一頁式設計。
