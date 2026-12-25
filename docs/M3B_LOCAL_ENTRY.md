# M3B — ordinary local portal entry and partial-entry recovery

Follow-up to #35 and #36, advancing #30 and #34. **Source candidate only.**
The later [innkeeper rendezvous](M3B_INN_RENDEZVOUS.md) adds an outdoor
meeting point for remote parties; the local mode below remains available
with InnRendezvous=0.
Dungeon Clear remains responsible for in-instance route selection, pulls,
triggers, scripts and encounters; this adds no parallel dungeon AI.

## Behaviour

- New opt-in `PlayerbotAutonomy.Operations.AutoEntry = 0`. Requires
  `AssembleGroups`, `TrustedDungeon` and `AutoExit`; existing enable,
  dry-run, kill switch, managed guild, exclusive leases and profile gates
  still apply. The current v2 profile remains normal RFC. No change to
  current deployed configuration or schema.
- After the exact locally created five-member group is durably confirmed,
  identify one unambiguous loaded outdoor area trigger targeting the
  selected profile's map. All five must initially be outside, unbound,
  on the source map within 150 yards of the same entrance and controlled
  by their dedicated random-bot sessions. Refuse transport/vehicle,
  combat, death, inaccessible or broken equipment, queues, and unknown
  or changed identity; no player-controlled party receives a request.
- Use the same ordinary mmap-backed `MotionMaster::MovePoint` primitive
  used by Playerbots' reach-area-trigger action, with path generation
  and without forced destination. Issue one movement request per turn,
  up to three per member spaced at least 30 seconds apart. No new
  pathfinding, cross-map travel, summon, teleport-to-entrance or special
  mount/flight handling.
- When every outside member is actually within the trigger geometry, the
  tank/leader enters first through `WorldSession::HandleAreaTriggerOpcode`.
  The handler performs real proximity, script hook, access/instance limit,
  and normal transfer checks. There is no direct TeleportTo into a dungeon
  or bypass of progression, attunement, lockout or scripted access.
  Observe the leader's real map/normal instance before requesting a
  follower. One request per turn, up to three per member spaced at least
  five seconds apart. A requested transfer is not an arrival receipt.
- An in-flight, locally requested transfer may wait within the immutable
  assembly budget even while normal gameplay colocation/control readiness
  is temporarily false. No start until all five are observed in the same
  exact normal instance; the usual fresh roster and trusted DC permit
  checks still run. Loss of ownership, failed entry, disable or timeout
  durably closes the operation.
- For partial entry without a consumed executor permit, keep a
  process-local receipt of the exact group, operation, loaded portal,
  GUIDs requested, and observed leader instance. On CLOSING, recover
  offline members using the existing bounded login path and wait for
  outstanding transfers. Only that receipt can authorize the existing
  normal outside exit/binding-safe group cleanup. A wrong instance,
  unreceipted arrival, permanent/extended/other bind, missing group,
  changed roster, missing receipt after restart or unknown state is a
  protected manual-recovery condition. No direct unbind or reset. Normal
  group SQL absence still fences lease release.
- Log `autonomy_expedition_entry` and `autonomy_expedition_entry_cleanup`
  on outcome changes with the operation ID, guild and group where present;
  `autonomy-operation status` includes last_entry_id, last_entry_reason,
  last exit and cleanup-login diagnostics. The original failure reason
  remains in the durable operation row.

## Verification and limits

Reviewed supported core `0554bcdd664ff6d85291ca2a10fd31d3e37e89e6`:
`ObjectMgr` loaded trigger table, `Player::IsInAreaTriggerRadius`,
`MotionMaster::MovePoint`, `WorldSession::HandleAreaTriggerOpcode` and
normal map entry/transfer path. Existing Playerbots
`696a009ceeeb400cfe40eedcd8a6c9333bdc1b59` area-trigger action and
Dungeon Clear v2 `a6627e6ad05445737090b41618346088e8637e1d` are unchanged.
The source-shape check guards the ordinary portal handler ordering; it
is not a game binary build. No new dependency APIs.

Standalone fake-engine coverage exercises remote/ambiguous entrance,
prebound/human/changed roster rejection, genuine approach request,
leader-first issuance, delayed transfer, explicit arrival, partial exit,
wrong instance, foreign bindings, retry budget, successful five-member
colocation and invalidated receipt. The SQL-backed controller harness
injects transfer acknowledgment and partial cleanup and verifies that
the scheduler retains leases/does not launch prematurely. The SQL test
requires disposable MySQL and is run by CI, not by this local fixture.

This is **nearby portal approach only**, not general world travel or
automatic placement of bots near a dungeon. Far-away parties decline
with `entry_no_local_outdoor_portal`. Realm mmaps, actual portal geometry,
worldport acknowledgment and genuine entry/exit/lockout/reward behaviour
need a combined server build and live acceptance. Broader metadata,
eligible multi-map/guild selection, cross-map world travel, dead/stuck
recovery and restart/lost ownership reconciliation remain open. Keep
AutoExit enabled while draining any admitted operation; disallow new
entry with AutoEntry off. Never activate based on source tests alone.
