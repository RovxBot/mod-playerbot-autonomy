# M3B — shared outdoor innkeeper rendezvous

Source candidate advancing #30 and #34. The operator explicitly requested
a portal to the closest innkeeper followed by group travel to the dungeon
entrance. This authorizes a narrow **outdoor** teleport for a confirmed,
exclusively leased, locally created autonomous party, not arbitrary world
teleportation or direct teleport into an instance.

## Flow

1. Confirm exact five-member managed group, identity, ownership and normal
   dungeon profile. Require all five alive, outdoors, unbound, out of
   combat/flight/transport, with ordinary dungeon access.
2. Search loaded area-trigger destinations for the selected map. Retain
   the nearest eligible static innkeeper on the same allowed outdoor
   continent as an entrance, using squared straight-line 3D distance;
   use trigger ID then spawn ID to break ties. Reject hostile, at-war,
   reputation-ineligible, wrong-phase, invalid, wandering, transport,
   pooled, inactive/grid-unregistered and ambiguous-template spawns.
   Index stable innkeepers once per configuration load; revalidate the
   selected live spawn data and faction/phase for all five before issuing
   staging transfers. Missing suitable inns fail closed.
3. Freeze the inn and entrance in a process-local operation receipt.
   Portal each member to the shared inn coordinates with normal
   `Player::TeleportTo` checks, one request per turn, at most three
   per member spaced five seconds apart. Already-near members within
   ten yards need no teleport. Observe actual arrival on the expected
   map at the inn for every member before proceeding. No hearthstone,
   homebind, item or progression changes.
4. Set followers to normal core follow movement behind their tank
   leader. Order the leader onto a normal mmap-generated path toward
   the entrance only when every follower is on the same map, following
   and within 30 yards. Pause the leader's own approach if the party
   spreads, wait for it to regroup, then continue. Retry overridden or
   stalled movement within bounded budgets (six follow commands per
   follower, twelve approach commands for the leader, ten-second
   spacing). Do not implement independent world or dungeon pathfinding.
5. At the entrance, release only matching operation-issued follow/
   approach movements and use the existing local portal positioning
   and ordinary area-trigger admission, tank first. Confirm the same
   actual normal instance for all five before Dungeon Clear can start.
   Existing Dungeon Clear route/pull/event and hard run timeout behavior
   remains unchanged.

The existing immutable assembly/operation deadlines apply throughout.
When closing before dungeon entry, wait for any pending outdoor transfer
and stop matching rendezvous movement before safe group cleanup. Stage
transfer receipts cannot authorize instance evacuation. Observed partial
dungeon entry still uses the original dungeon-specific exit proof.
Human takeover, invalidated ownership or lost receipt after restart
continues to require protected reconciliation rather than guessing.

## Configuration and logs

- `PlayerbotAutonomy.Operations.AutoEntry = 0` remains the default-off
  gate; the usual trusted provider, AutoExit, real group, guild/profile,
  progression and exclusive lease prerequisites still apply.
- `PlayerbotAutonomy.Operations.InnRendezvous = 1` chooses shared inn
  staging when AutoEntry is enabled. Set 0 for the former local-only
  150-yard approach. A selected receipt is immutable; drain active
  operations before changing modes.
- `PlayerbotAutonomy.Operations.AssemblySeconds = 600` default, valid
  range 30–1800, includes durable assembly, staging and travel. Existing
  explicit values are not overwritten. Active dungeon RunSeconds is
  unchanged.
- `autonomy_expedition_rendezvous` records operation/guild/group,
  dungeon map, entrance trigger, inn spawn and outdoor map once per
  selection. The existing entry-outcome log/status shows staging,
  formation, ordinary entry and failure reasons. Tune using observed
  timeouts and real realm routing; keep AutoExit enabled while draining.

## Evidence and limits

Reviewed pinned playerbots core
`0554bcdd664ff6d85291ca2a10fd31d3e37e89e6` creature/grid spawn cache,
DBC factions/map/phase/reputation, normal map/teleport, MotionMaster
follow and point movement APIs. Playerbots
`696a009ceeeb400cfe40eedcd8a6c9333bdc1b59` and Dungeon Clear
`a6627e6ad05445737090b41618346088e8637e1d` are unchanged.

Fake-engine tests exercise remote parties, hostile/phase/inactive/pooled/
different-map rejection, no eligible inn, staged transfer and delayed
acknowledgment, all-arrivals barrier, formation and lag pause/resume,
ordinary leader-first portal, same-instance proof, rejection budget and
cancellation during outdoor transfer. Existing local-mode and partial
dungeon-entry regressions remain.

Closest is geometric, not estimated path time. Static spawn metadata is
not a guarantee that a dynamically changed or dead NPC is present.
Terrain, hostile travel, bot AI movement interference, path generation
for long distances, real transfer ack and clientless group formation
need combined server build and live validation. No new outdoor routing
engine, mount/flight automation or automatic resurrection; existing
bounded failure/cleanup applies. This PR does not extend the current
normal RFC profile or single managed-guild pilot; later selection and
provider metadata work is still required for broad Classic/TBC runs.
No deployed configuration changes or live acceptance are implied.
