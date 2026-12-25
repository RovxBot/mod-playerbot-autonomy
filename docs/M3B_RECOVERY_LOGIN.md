# M3B — lease-preserving cleanup login

Follow-up to the bounded run and exit slice (#30, #34). Source candidate only;
this is not live dungeon acceptance or a broad scheduling rollout.

When `PlayerbotAutonomy.Operations.AutoExit=1`, a disconnected participant of
a durably confirmed CLOSING normal party can be logged back in for cleanup.
The exact same locally created group, leader and five members must still be
present; all five need valid M1 identity, dedicated account, managed guild,
faction, character-cache group and exclusive operation lease. Connected
members must still be bot-controlled. Changed ownership, human sessions,
missing groups, restarts and unknown evidence fail closed.
The director asks the Dungeon Clear executor to stop, but a bounded cleanup
login may proceed before its quiescence receipt (for example, if the leader
is offline). No executor can resume a CLOSING operation. Exit/disband still
require the existing separate stop, exit and durable core group absence gates.

No new playerbots API, configuration key, SQL migration, reward, resurrection
or direct binding mutation. The M1 lease and routine maintenance veto remain
intact. Use the existing masterless random-bot login path: the v1 login veto
allows one synchronous ingress and only that GUID's pending callback. The
guard is world-thread-local and unavailable to enrollment-stage reservations.
A pre-existing pending request is never adopted. Playerbots checks the veto
before inserting into its per-GUID pending-login map and again before
materialization; duplicate requests while pending are refused by the holder.
The source-shape CI checks this ordering at the pinned playerbots revision
`696a009ceeeb400cfe40eedcd8a6c9333bdc1b59`; review this invariant on upgrade.
The optional interface tests use `40930135af9085385ecd889520979d42025415fa`.
The current pilot admits at most one real operation; recovery is serialized.

At most three attempts per disconnected member, with a 30-second grant and
retry backoff. Expired callbacks are vetoed; a still-pending holder must
finish its own disposal. If retries exhaust, preserve the operation and
all leases for manual recovery rather than release the party prematurely.
Disabling AutoExit revokes the grant; disabling new activity alone does not.
No recovery capability survives a restart or an untrusted group change.
A successful login is not evidence of safe arrival, death recovery, executor
quiescence or dungeon completion.

Observe `autonomy_expedition_cleanup_login` (id, guild, guid, attempt)
and `autonomy-operation status` (cleanup_login_guid, decision). Pending,
expired, foreign pending, retry backoff and retry budget decisions indicate
where cleanup is waiting. The existing stop/exit logs retain the original
run outcome. The [local portal follow-up](M3B_LOCAL_ENTRY.md) covers ordinary entry and cleanup without a consumed permit when the exact local portal receipt proves the instance. World-scale travel, death/stuck recovery, and broad Classic/TBC provider selection remain outstanding.

Tests: C++17/20 fence and actual CoreGroupPort with fake engine APIs, M1
provider with pinned v1 header and simulated async ingress, missing-interface
checks, source-contract checks and the SQL-backed fixture's injected timeout,
offline member, duplicate login and callback/exit sequence. These are not
an actual playerbots login, game binary build, or live realm test. The SQL
fixture runs in CI against disposable MySQL; confirm those jobs and a combined
worldserver build before rollout.
