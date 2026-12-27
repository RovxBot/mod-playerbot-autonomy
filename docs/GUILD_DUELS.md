# Managed guild practice duels

This is a default-off, bounded social activity for actual enrolled members of
explicitly managed guilds. It requires the optional native bot-duel capability
contract version 1 in the installed Playerbots module. A missing capability
fails closed, with an error if the feature is requested.

The director visits one managed guild per configured interval, chooses two
eligible ungrouped members of similar level who are already within 10 yards of
each other in the configured outdoor capital-gate area, and claims both through
the existing operation cache. The actual core creates the flag and handles
acceptance, countdown, combat, achievements and native completion. No bot is
summoned, teleported, made hostile, given rewards artificially or assigned a
human master. The coordinates are approximate gate centres; the native
duel-area, phase and range checks are authoritative. The feature does not
guarantee that random world roaming brings a pair to either gate.

The scheduler admits at most two concurrent pairs by default, one per guild,
with a ten-minute guild cooldown and two-minute hard duel deadline. It rotates
through guilds and member candidates. The default level ceiling is 70; the
maximum permitted level ceiling is 70. The master switch, duel switch and
operation kill switch all prevent new requests and close active owned duels.
A duel cannot reserve a dungeon participant; the high-bit local lease namespace
is disjoint from the persisted dungeon operation IDs.

A duel lease is process-local because no native duel, group, instance, AI
override, or operation-owned object survives logout/restart. The scheduler
waits for the durable dungeon recovery pass before selecting new activities.
During operation, it checks both bot identities, exact native flag, guild
ownership, location and lease. A timeout interrupts only that exact duel
without manufacturing a victory. If control changes, the now native-owned
duel is not interrupted or manipulated. All leases are released on completion,
timeout, control handoff or shutdown. The module never disbands groups as part
of dueling.

## Operator validation

- Build the matching Playerbots capability and this director together, then
  enable the duel settings in the installed module configuration.
- Look for `autonomy_duel_status` (once per minute) to see whether eligible
  members are actually reaching either gate.
- Look for `autonomy_duel` events: request, native end, timeout or control
  handoff. A native end means the exact flag disappeared, not proof of a
  specific duel winner.
- Confirm both factions visibly duel, normal combat stops on timeout, and
  concurrent dungeon activity, human-run guilds and human-initiated duels
  are unaffected. Check logs, map tick time and restart recovery.
- Disable the duel switch to stop scheduling. Existing controlled duel
  cleanup runs on the next observation; no SQL migration or world restart
  is required for an ordinary config reload.

Tests cover deterministic selection and lifecycle decisions, the real
scheduler against engine-boundary fakes, and missing-capability compilation.
The combined server build, gate coordinates, native gameplay and live
performance must still be validated on the realm.
