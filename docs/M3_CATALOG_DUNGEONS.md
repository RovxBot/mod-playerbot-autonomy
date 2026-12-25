# Managed guild dungeon catalog

This is an opt-in expansion of the real-party expedition scheduler, not a
second dungeon execution engine. Dungeon Clear supplies its loaded normal
Classic/TBC five-player map catalog with minimum level, optional equipment
floor and actual encounter mask. Map selection is independent of a single
pilot guild. All parties still require verified managed guild ownership,
five persistent random bots, tank/healer/three damage roles, regular
access and no incompatible groups, bindings or human control.

The scheduler rotates through managed guilds and eligible map IDs, skips
recently attempted maps during a configurable cooldown and tries alternate
members when ordinary map access is denied. Selection and admission are
bounded. One autonomous execution is permitted at a time; support for
simultaneous Dungeon Clear controllers is not part of this release.

The selected map, profile version, expansion ceiling and required
encounter mask are persisted in the proposal transaction. Restart recovery
never invents an identity, launches a migrated unknown route, or interprets
a missing receipt as a successful run. The existing owned-party innkeeper
rendezvous, formation travel, ordinary area-trigger entry, authorized
Dungeon Clear start and exact-instance exit/cleanup apply to each choice.
The normal roster, route, pulls, events and encounter evidence remain
owned by Dungeon Clear. No direct teleport into the instance is allowed.

## Configuration

Deploy the matching Dungeon Clear catalog provider before enabling this
consumer. Both sides must use the same expansion ceiling. For TBC:

```ini
DungeonClear.Autonomy.Enable = 1
DungeonClear.Autonomy.MaxExpansion = 1

PlayerbotAutonomy.Operations.Enable = 1
PlayerbotAutonomy.Operations.DryRun = 0
PlayerbotAutonomy.Operations.AssembleGroups = 1
PlayerbotAutonomy.Operations.TrustedDungeon = 1
PlayerbotAutonomy.Operations.AutoEntry = 1
PlayerbotAutonomy.Operations.AutoExit = 1
PlayerbotAutonomy.Operations.InnRendezvous = 1
PlayerbotAutonomy.Operations.CatalogDungeons = 1
PlayerbotAutonomy.Operations.RealmMaxExpansion = 1
PlayerbotAutonomy.Operations.MaxReal = 1
PlayerbotAutonomy.Operations.CrossGuild = 0
PlayerbotAutonomy.Operations.MapCooldownSeconds = 900
```

For Classic set both expansion limits to zero. The former PilotProfile
and PilotGuild settings apply only with CatalogDungeons disabled.
New catalog selection defaults off; existing preferences are not
overwritten. Drain before switching modes. The existing assembly
(default 600 seconds), active-run (3600 seconds), no-progress (600 seconds)
and general cooldown (300 seconds) controls remain authoritative.
The map cooldown and rotation cursor are process-local. For larger
populations ensure the configured roster budget and freshness cover the
managed guilds; capacity and stale evidence are rejected, not bypassed.

## Observe and iterate

Use the existing administrator operation status/plan commands and logs.
The catalog inventory reports map/profile, minimum level, encounter mask,
and eligibility or rejection reason once after configuration. Per-operation
lifecycle logs identify the guild, map, immutable profile and required
mask, phase, deadline, success and outcome. Rendezvous and entry logs
identify the actual inn and entrance, and the exit outcome identifies
cleanup or a protected pending reconciliation. Compare those with Dungeon
Clear run/encounter logs to identify reproducible routing and event fixes.

The provider excludes unsupported split-wing maps, non-normal/non-five
player maps and maps without sufficient portal, roster or encounter
evidence. Real dungeon coverage depends on the loaded realm data.
Never treat an eligible catalog row as a verified dungeon clear. The
deadline stops execution and requests safe evacuation; a disconnected,
human-controlled or otherwise unreconciled member retains protection
rather than being forcibly moved or disbanded without proof.

For rollback disable admission using the kill switch, keep exit enabled,
wait for confirmed terminal cleanup and retain the additive character
database route table. Older active real operations have an unknown route
after migration and reconcile only. Do not downgrade while a new
operation or cleanup remains active.
