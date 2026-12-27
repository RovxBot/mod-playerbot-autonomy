# Managed guild practice duels

This default-off social activity requires the native practice travel and duel
capability (both contract version 1). Missing capability fails closed.

The director visits one managed guild per configured interval and reserves
one eligible ungrouped persistent bot, with at most two attendees per guild. It assigns an individual outdoor gate
waiting position. Playerbots uses its existing travel graph, mounts and
transport to navigate; the director does not summon bots or inject teleports.
The exact coordinates are approximate. The native adapter rejects positions
outside the faction's zone, in water, with invalid terrain or without the
duel-area flag. Unreachable positions time out.

After arrival, a bot waits and recovers. Two ready attendees of the same
faction, including members of different managed guilds, can reserve a free
ring if their levels differ by at most the configured spread. They travel to
separate starting positions; the ordinary native challenge is cast only once
both have arrived and the core's range, phase and area checks pass. Four rings
per faction are separated by at least 110 yards and eight individually
reserved waiting positions are spaced 10 yards apart. These waiting positions
remain reserved during the match to allow an orderly return.

After native completion or the hard duration limit, attendees return to
their waiting positions, recover using existing food/drink and natural
regeneration, then leave the activity for a per-character cooldown.
The ring is held until both have returned or bounded cleanup expires.
Travel, waiting, ring approach and recovery all have finite deadlines.

Leases share the expedition operation cache, with disjoint high-bit IDs.
Managed ownership, dedicated account identity, guild membership and lease
ownership are checked repeatedly. Human control, grouping, combat, death,
and incompatible activity take precedence; a real-player handoff is never
interrupted. Timed-out native duels are interrupted only if their exact
original flag matches and both characters remain dedicated. No rewards,
gear, health or achievements are generated directly. Process shutdown
releases leases; native duels are process-local.

## Configuration and validation

- Enable the feature only with the matching native capability.
- Set MaxConcurrent to 8 with SpotsPerFaction=4 and WaitingPerFaction=8 for
  up to four pairs per faction. Waiting capacity includes returning and
  actively dueling attendees, so it does not create an unbounded queue.
- TravelSeconds=900, WaitSeconds=300, RestSeconds=120 and DurationSeconds=180
  are recommended starting limits. The ring approach has a 120-second limit.
- Check autonomy_duel_status (one summary per minute) for admissions,
  requests, invalid points, travel/wait timeouts, and current occupancy.
- Check autonomy_duel_attendance and autonomy_duel for state transitions.
  Native completion is not proof of a particular winner.
- Verify both outdoor gates have reachable positions, multiple visibly
  separated duels, and returning/recovering characters. The new coordinates,
  movement, combined compilation and gameplay still require realm validation.
- Disable the duel switch to drain the activity. A geometry/capacity change
  while active also drains it; re-enable after the drain. No SQL migration.

The standalone suite checks ring separation, matching and runtime scheduling
against deterministic core/lease fakes, plus the missing-capability path.
