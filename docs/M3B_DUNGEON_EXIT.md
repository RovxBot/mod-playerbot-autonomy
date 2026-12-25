# M3B — bounded active-run stop and owned dungeon exit

First implementation slice of #34 and #30. **Source candidate only**; not an
expedition rollout or permission to turn on the RFC pilot. The existing
dungeon-clear bridge still supplies routing, pulls, mechanics and encounter
completion. No dungeon-clear AI or core code is modified.

## Behaviour

* The active-run timer freezes at the instant the trusted provider consumes
  the permit. It is capped by the existing immutable proposal deadline; an
  operator reload cannot extend it. The provider's periodic authorization
  check stops execution on expiry even if SQL readback is delayed. The
  operation then records `dungeon_hard_run_timeout` and enters CLOSING.
* New opt-in `PlayerbotAutonomy.Operations.AutoExit = 0`. Only a durably
  confirmed, five-member normal group with a matching consumed **and
  quiescent** executor permit can use it. Revalidate the same locally
  created group, exact roster, M1 identity, faction, managed guild,
  dedicated account, current session, exclusive operation lease, queue and
  normal instance identity before requesting transfer.
* Use the core's loaded `ObjectMgr::GetGoBackTrigger` destination and
  ordinary `Player::TeleportTo` (no GM flags). Reject missing or
  instanceable destinations. This deliberately permits abandonment while
  a living participant is in combat. One request per scheduler turn, at
  most three per member; successful initiation is not an arrival receipt.
  Other eligible members can still exit after a member exhausts retries.
  Dead participants must recover normally; no resurrection, loot, reset,
  corpse relocation or arbitrary teleport coordinates are introduced.
* Disband only after everybody is observed outside, alive and out of combat.
  Admission required no pre-existing binds. After exact exit proof, the
  core's ordinary group leave may remove **only** the nonpermanent,
  nonextended normal bind to this exact map/instance. Permanent, heroic,
  unrelated or unknown bindings cause protected recovery. No direct reset,
  saved-data deletion or unbind call. Core's normal entry limits remain in
  effect. Five leases are retained until core group SQL absence is verified;
  M1 persists. An absent group with a confirmed member offline or still
  inside/teleporting is not sufficient evidence of safe absence.
* Emit INFO logs `autonomy_expedition_start`, `autonomy_expedition_stop`,
  `autonomy_expedition_exit`, and durable `autonomy_expedition` state
  changes, correlated by operation ID. Stop includes actual observed
  encounter/required masks, objectives, map/instance and reason; terminal
  rows preserve the run cause rather than rewriting it as cleanup success.
  Exit logs are emitted only on reason changes, not on AI ticks. Inspect
  `autonomy-operation status` for last exit reason and run deadline.
  Make both module logger and its chosen appender accept INFO for collection.

## Boundaries and rollout

The operator must explicitly opt in to automatic exit; keep the switch on
while draining admitted runs even if the main scheduling switch or kill switch
is used. Do not change any current deployment configuration in this PR.
Core SQL cancellation and exit are separate: if durable readback is
unavailable, Dungeon Clear stops on the deadline but evacuation waits for
durable CLOSING and an exact stop receipt. After restart, ownership and permit
cannot be inferred from a persisted group ID: manual reconciliation remains
required. The [cleanup-login follow-up](M3B_RECOVERY_LOGIN.md) covers disconnected
members of exact verified local groups. The [local portal follow-up](M3B_LOCAL_ENTRY.md) covers ordinary entry and receipt-backed partial-entry cleanup. Safe natural death recovery and world-scale travel remain open under #30. Broad provider metadata, all managed guilds, simultaneous
operations and per-map selection/backoff remain open under #34.

Core source inspected at `0554bcdd664ff6d85291ca2a10fd31d3e37e89e6`:
`ObjectMgr::GetGoBackTrigger`, `Player::TeleportTo`,
`Player::ResetInstances(INSTANCE_RESET_GROUP_LEAVE)`,
`Group::ForcedDisband`, and `InstancePlayerBind`. Existing v2 provider
contract pin `a6627e6ad05445737090b41618346088e8637e1d` is unchanged.
No new dependent API or SQL migration.

## Evidence and verification

Run the standalone policy, enrollment, real group controller and real
CoreGroupPort-with-fake-engine checks in both C++17 and C++20 (including
missing DC headers), Python unit discovery and scaffold verification. The
core-group regression covers wrong instance, human handoff, foreign/permanent/
extended/heroic binds, missing/instanceable portal, rejected transfer, transfer
acknowledgement, natural recovery wait, retry exhaustion, binding revalidation
and ordinary disband; the fixture models core group leave rather than actually
performing it. The disposable MySQL/controller fixture also covers success and
hard timeout, matching stop before exit, delayed deletion and retained leases.

A combined build, the disposable MySQL suite and real portal/teleport
acknowledgements, natural recovery, lockout/loot preservation and player/GM/RDF
regressions remain release gates. The standalone/fake-engine tests do not prove
that a dungeon expedition is operational on the live realm.
