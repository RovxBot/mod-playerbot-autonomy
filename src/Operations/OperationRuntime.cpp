#include "OperationRuntime.h"
#include "DungeonSelection.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <set>
#include <sstream>

#include "AiFactory.h"
#include "CharacterCache.h"
#include "Guild.h"
#include "Guild/GuildRuntime.h"
#include "GuildMgr.h"
#include "Item.h"
#include "LFGMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"

namespace PlayerbotAutonomy
{
namespace
{
thread_local OperationRuntime* RecoveryLoginOwner = nullptr;
bool AuthorizeOperationRecoveryLogin(uint32 guid)
{
    return RecoveryLoginOwner && RecoveryLoginOwner->AuthorizeRecoveryLogin(guid);
}
}
#if AUTONOMY_DC_BRIDGE
namespace
{
std::atomic<OperationRuntime*> BridgeOwnerRuntime{nullptr};
bool AuthorizeBridge(DcAutonomy::Permit const& p, bool consume)
{
    auto* runtime = BridgeOwnerRuntime.load(std::memory_order_acquire);
    return runtime && runtime->Authorize(p, consume);
}
DcAutonomy::Owner const BridgeOwner{DcAutonomy::Version, AuthorizeBridge};
}
#endif
OperationRuntime& Operations()
{
    static OperationRuntime runtime;
    return runtime;
}
void OperationRuntime::Configure(OperationSettings settings)
{
    _settings = settings;
    if (!settings.AutoExit || !settings.Valid())
        _recoveryLogin.Clear();
    if (!settings.Valid())
    {
        _settings.Enabled = false;
        _decision = "invalid_configuration";
    }
    if (settings.AssembleGroups && !Groups().Available())
    {
        _settings.Enabled = false;
        _decision = "core_group_adapter_unavailable";
    }
    Groups().ConfigurePilot(settings.PilotProfile, settings.RealmMaxExpansion);
    Groups().ConfigureInnRendezvous(settings.InnRendezvous);
    Groups().ConfigureCatalog(settings.CatalogDungeons);
    LOG_INFO("module", "autonomy_dungeon_scheduler requested={} enabled={} real={} catalog={} realm_max_expansion={} "
                       "refresh_budget={} max_snapshot_age={} decision={}",
             settings.Enabled, _settings.Enabled, _settings.AssembleGroups, _settings.CatalogDungeons,
             _settings.RealmMaxExpansion, _settings.RefreshBudget, _settings.Rules.MaxAge, _decision);
    _catalogLogged = false;
    _nextSchedulerReport = 0;
    _nextGuildReport.clear();
    _planIn = _refreshIn = 0;
    if (!_settings.Enabled)
    {
        _roster.clear();
        _completeGuilds.clear();
        _refreshGuids.clear();
        _refreshAt = 0;
    }
}
void OperationRuntime::Start(std::string const& info)
{
    _owner = std::this_thread::get_id();
    _now = _clock ? _clock() : static_cast<uint64>(std::time(nullptr));
    _elapsedMs = 0;
    if ((!RecoveryLoginOwner || RecoveryLoginOwner == this) &&
        Runtime().RegisterRecoveryLoginAuthorizer(&AuthorizeOperationRecoveryLogin))
        RecoveryLoginOwner = this;
#if AUTONOMY_DC_BRIDGE
    _providerIdentity = _ids();
    if (!_providerIdentity) _providerIdentity = 1;
    OperationRuntime* expected = nullptr;
    if (!(BridgeOwnerRuntime.compare_exchange_strong(expected, this) || expected == this) ||
        !DcAutonomy::RegisterOwner(&BridgeOwner)) _decision = "dungeon_owner_provider_conflict";
#endif
    // Recovery runs even with activities off. This pool touches module tables
    // only, and all SQL after initialization uses the asynchronous worker.
    _opened = _store.Initialize(info);
    _recovered = false;
    _recoveryCursor = 0;
    if (!_opened)
        _decision = "operation_store_unavailable";
}
RosterMember OperationRuntime::Observe(uint32 guid, uint32 guild, bool managed) const
{
    RosterMember m;
    m.Guid = guid;
    m.Guild = guild;
    m.Managed = managed;
    m.ObservedAt = _now;
    if (!OnWorldThread())
        return m;
    auto c = Guilds().Candidate(guid);
    m.Account = c.Enrollment.Account;
    m.Faction = c.Faction;
    m.Class = c.Class;
    m.Identity = c.Enrollment.IdentityValid && c.Enrollment.Guild == guild;
    m.Persistent = c.Enrollment.State == EnrollmentState::Persistent;
    m.Dedicated = c.Enrollment.AccountIsRandomBot;
    m.Online = c.Online;
    m.Available = c.Available;
    m.Restriction = c.Reason;
    m.Reservation = Runtime().Cache().OperationOwner(guid);
    if (Runtime().Cache().Reserved() == guid)
        m.Reservation = UINT64_MAX;
    auto objectGuid = ObjectGuid::Create<HighGuid::Player>(guid);
    auto* entry = sCharacterCache->GetCharacterCacheByGuid(objectGuid);
    if (entry)
        m.Level = entry->Level;
    m.Grouped = entry && !entry->GroupGuid.IsEmpty();
    auto* player = ObjectAccessor::FindConnectedPlayer(objectGuid);
    m.HumanControlled = !c.Available && c.Reason.find("human") != std::string::npos;
    if (!player)
        return m;  // Offline role/equipment evidence remains unknown.
    auto* ai = GET_PLAYERBOT_AI(player);
    if (!ai || !c.Enrollment.AccountIsRandomBot || IsRealPlayer(player) || IsSelfBot(player) ||
        ai->HasGameClientMaster() || sRandomPlayerbotMgr.GetPlayerBot(objectGuid) != player)
    {
        m.HumanControlled = true;
        return m;
    }
    auto* actualGuild = sGuildMgr->GetGuildById(guild);
    m.Identity = m.Identity && player->GetGuildId() == guild && actualGuild && actualGuild->GetMember(objectGuid);
    m.Level = player->GetLevel();
    m.Grouped = player->GetGroup() || player->GetOriginalGroup() || (entry && !entry->GroupGuid.IsEmpty());
    m.Queued = player->InBattlegroundQueue() || sLFGMgr->GetState(objectGuid) != lfg::LFG_STATE_NONE;
    m.InInstance = !player->GetMap() || player->GetMap()->IsDungeon() || player->InBattleground() || player->InArena();
    auto tabs = AiFactory::GetPlayerSpecTabs(player);
    uint32 maximum = 0, winners = 0;
    for (auto const& tab : tabs)
        if (tab.second > maximum)
        {
            maximum = tab.second;
            winners = 1;
        }
        else if (tab.second == maximum)
            ++winners;
    m.Spec = AiFactory::GetPlayerSpecTab(player);
    // Strategy and spec must agree. No role is inferred just from class, and
    // untalented/tied specs do not inherit AiFactory's fallback choice.
    bool unique = maximum > 0 && winners == 1;
    auto strategyRole =
        EvidenceRole(PlayerbotAI::IsTank(player), PlayerbotAI::IsHeal(player), PlayerbotAI::IsDps(player), unique);
    auto specRole = EvidenceRole(PlayerbotAI::IsTank(player, true), PlayerbotAI::IsHeal(player, true),
                                 PlayerbotAI::IsDps(player, true), unique);
    m.Role = strategyRole == specRole ? strategyRole : CombatRole::Unknown;
    m.EquippedItemLevel = ai->GetEquipGearScore(player);  // Actual equipped average, not fabricated gearscore.
    auto* main = player->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
    m.EquipmentKnown = main && !main->IsBroken() && m.EquippedItemLevel > 0;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        if (auto* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            if (item->IsBroken())
            {
                m.EquipmentKnown = false;
                m.Restriction = "broken_equipment";
            }
    for (uint32 skill : {164u, 165u, 171u, 182u, 186u, 197u, 202u, 333u, 393u, 755u, 773u})
        if (auto value = player->GetPureSkillValue(skill))
            m.Professions[skill] = value;
    return m;
}
void OperationRuntime::Refresh()
{
    if (!Guilds().Ready())
    {
        _decision = "ownership_or_m1_snapshot_unready";
        return;
    }
    if (_refreshAt >= _refreshGuids.size())
    {
        _refreshGuids.clear();
        _refreshAt = 0;
        _refreshOverflow = false;
        auto it = Guilds().Intents().upper_bound(_guildCursor);
        if (it == Guilds().Intents().end())
        {
            _guildCursor = 0;
            it = Guilds().Intents().begin();
        }
        if (it == Guilds().Intents().end())
            return;
        _guildCursor = it->first;
        auto const& intent = it->second;
        _refreshGuild = intent.Guild;
        // Do not publish a partially refreshed roster as a complete snapshot.
        _completeGuilds.erase(_refreshGuild);
        auto view = Guilds().Inspect(intent);
        _refreshSafe = intent.Phase == GuildPhase::Managed && view.Safe;
        if (!_refreshSafe)
        {
            for (auto m = _roster.begin(); m != _roster.end();)
                if (m->second.Guild == _refreshGuild)
                    m = _roster.erase(m);
                else
                    ++m;
            _completeGuilds.erase(_refreshGuild);
            _decision = view.Reason;
            return;
        }
        auto* guild = sGuildMgr->GetGuildById(_refreshGuild);
        if (!guild)
            return;
        for (auto const& member : guild->GetUnorderedMembers())
            _refreshGuids.push_back(member.first);
        std::sort(_refreshGuids.begin(), _refreshGuids.end());
        for (auto m = _roster.begin(); m != _roster.end();)
            if (m->second.Guild == _refreshGuild &&
                !std::binary_search(_refreshGuids.begin(), _refreshGuids.end(), m->first))
                m = _roster.erase(m);
            else
                ++m;
    }
    for (uint32 n = 0; n < _settings.RefreshBudget && _refreshAt < _refreshGuids.size(); ++n)
    {
        auto guid = _refreshGuids[_refreshAt++];
        // Never grow beyond the configured planner bound, even with 64 guilds.
        if (_roster.size() >= _settings.Rules.MaxCandidates && !_roster.count(guid))
        {
            _decision = "roster_capacity_exceeded";
            _refreshOverflow = true;
            _completeGuilds.erase(_refreshGuild);
            break;
        }
        _roster[guid] = Observe(guid, _refreshGuild, _refreshSafe);
    }
    if (_refreshAt == _refreshGuids.size() && !_refreshOverflow)
        _completeGuilds.insert(_refreshGuild);
}
PartyPlan OperationRuntime::Plan(uint32 guild) const
{
    if (_settings.AssembleGroups && !_settings.CatalogDungeons && guild != _settings.PilotGuild)
    {
        PartyPlan outside;
        outside.Guild = guild;
        outside.Reason = "outside_pilot_guild";
        return outside;
    }
    if (!_completeGuilds.count(guild))
    {
        PartyPlan incomplete;
        incomplete.Guild = guild;
        incomplete.Reason = "roster_refresh_incomplete_or_unmanaged";
        return incomplete;
    }
    std::vector<RosterMember> candidates;
    uint32 faction = 2;
    for (auto const& item : Guilds().Intents())
        if (item.second.Guild == guild && item.second.Phase == GuildPhase::Managed)
            faction = item.second.Faction;
    for (auto const& item : _roster)
        if ((item.second.Guild == guild || _settings.Rules.CrossGuild) && _completeGuilds.count(item.second.Guild))
        {
            auto m = item.second;
            m.Reservation = Runtime().Cache().OperationOwner(m.Guid);
            if (Runtime().Cache().Reserved() == m.Guid)
                m.Reservation = UINT64_MAX;
            candidates.push_back(std::move(m));
        }
    auto rules = _settings.Rules;
    if (_settings.AssembleGroups)
    {
        if (_settings.CatalogDungeons)
        {
            auto profiles = CatalogCandidates(_settings.RealmMaxExpansion);
            if (profiles.empty())
            {
                PartyPlan unavailable;
                unavailable.Guild = guild;
                unavailable.Reason = "dungeon_catalog_unavailable_or_empty";
                return unavailable;
            }
            auto last = _lastCatalogMapByGuild.find(guild);
            return PlanCatalogParty(candidates, rules, std::move(profiles), guild, faction, _now,
                                    last == _lastCatalogMapByGuild.end() ? 0 : last->second,
                                    _catalogMapCooldown, [this](auto const& m, auto const& route)
                                    { return Groups().CatalogCandidate(m, route); });
        }
        auto route = LegacyDungeon(_settings.RealmMaxExpansion);
        auto profile = _settings.PilotProfile == 1 ? ResolveDungeon(route) : std::nullopt;
        if (!profile)
        {
            PartyPlan unavailable;
            unavailable.Guild = guild;
            unavailable.Reason = "dungeon_profile_provider_unavailable_or_invalid";
            return unavailable;
        }
        rules.MinLevel = std::max(rules.MinLevel, profile->MinLevel);
        rules.MaxLevel = std::min(rules.MaxLevel, route.RealmExpansion ? 70u : 60u);
        rules.MinItemLevel = std::max(rules.MinItemLevel, profile->MinItemLevel);
        auto plan = PlanParty(candidates, rules, guild, faction, _now);
        if (plan.Complete())
            plan.Route = route;
        return plan;
    }
    return PlanParty(candidates, rules, guild, faction, _now);
}
bool OperationRuntime::ManagedGuilds(Operation const& operation, bool stopping) const
{
    if (!OnWorldThread() || !Runtime().ProtectionAvailable() || !Runtime().Cache().Ready() ||
        (!stopping && !Guilds().Ready()))
        return false;
    std::set<uint32> guilds;
    for (auto const& m : operation.Members)
        guilds.insert(m.Guild);
    for (auto guild : guilds)
    {
        bool safe = false;
        for (auto const& item : Guilds().Intents())
            if (item.second.Guild == guild && Guilds().Inspect(item.second).Safe)
                safe = true;
        if (!safe)
            return false;
    }
    return true;
}
bool OperationRuntime::Validate(Operation const& operation, bool requireLease) const
{
    std::optional<DungeonCandidate> profile;
    if (operation.Execution == ExecutionMode::RealGroup)
    {
        if (!operation.Route.Valid() || operation.Route.RealmExpansion != _settings.RealmMaxExpansion ||
            operation.Route.IsCatalog() != _settings.CatalogDungeons ||
            (!_settings.CatalogDungeons && (operation.Guild != _settings.PilotGuild ||
             operation.Route.Profile != _settings.PilotProfile)))
            return false;
        profile = ResolveDungeon(operation.Route);
        if (!profile)
            return false;
    }
    if (!ManagedGuilds(operation)) return false;
    uint32 low = 80, high = 0;
    bool owned = false;
    if (operation.Execution == ExecutionMode::RealGroup && operation.Group)
    {
        owned = RealGroupExecutor::Owned(operation, Groups().Inspect(operation.Group));
        if (!owned) return false;
    }
    for (auto const& member : operation.Members)
    {
        auto m = Observe(member.Guid, member.Guild, true);
        if (owned)
        {
            // The group adapter has verified every live session, exact member
            // slot, M1 identity, queues and control. Recruitment's deliberately
            // ungrouped Candidate() is not an availability policy for our group.
            m.Grouped = m.InInstance = false;
            m.Online = m.Available = true;
        }
        if (profile && !DungeonEligible(*profile, m.Level, m.EquippedItemLevel))
            return false;
        if (!RosterRejection(m, _settings.Rules, operation.Guild, operation.Faction, _now, operation.Id).empty() ||
            m.Account != member.Account || m.Role != member.Role || m.Reservation != (requireLease ? operation.Id : 0))
            return false;
        low = std::min(low, m.Level);
        high = std::max(high, m.Level);
    }
    return high - low <= _settings.Rules.LevelSpread;
}
void OperationRuntime::Save(Operation next, Operation const* before)
{
    _before = before ? std::optional<Operation>(*before) : std::nullopt;
    _pending = std::move(next);
    ++_writes;
    _age = 0;
    _transaction.emplace(_store.Save(*_pending, _before ? &*_before : nullptr));
    _transaction->AfterComplete(
        [this](bool success)
        {
            if (!success)
                ++_failures;
            _readback = true;  // Never publish or release on an acknowledgement alone.
        });
}
void OperationRuntime::Read(uint64 id)
{
    ++_queries;
    _query.emplace(_store.Load(id).WithPreparedCallback(
        [this, id](PreparedQueryResult result)
        {
            Operation durable;
            uint64 leases = 0;
            if (!OperationStore::Decode(result, durable, leases))
            {
                ++_failures;
                // A real sentinel is confirmed absence. A failed/corrupt read is
                // uncertainty and retains the intent for bounded retry/recovery.
                if (result && result->Fetch()[0].IsNull() && _pending && !_before)
                {
                    Runtime().Cache().ReleaseOperation(id);
                    _pending.reset();
                    _decision = "proposal_not_committed";
                }
                else
                {
                    _readback = true;
                    _retryIn = 5000;
                }
                return;
            }
            bool expectedLeases = durable.State == OperationState::Reserved ||
                                  durable.State == OperationState::Assembling ||
                                  durable.State == OperationState::Active || durable.State == OperationState::Closing;
            if (_pending && !_before && !SameOperation(durable, *_pending))
            {
                // No core action is possible before proposal readback. Reject
                // the collision without adopting or cancelling the other intent.
                Runtime().Cache().ReleaseOperation(id);
                _pending.reset();
                ++_conflicts;
                _cooldownUntil = _now + _settings.CooldownSeconds;
                _decision = "proposal_id_collision_rejected";
                return;
            }
            if ((expectedLeases && leases != durable.Members.size()) || (Terminal(durable.State) && leases))
            {
                ++_failures;
                _decision = "durable_lease_mismatch";
                _operations[id] = durable;
                _recoverId = id;
                _pending.reset();
                _before.reset();
                return;
            }
            if (_pending)
            {
                if (!SameOperation(durable, *_pending))
                {
                    if (_before && SameOperation(durable, *_before))
                    {
                        // Failed mutation: retain the committed state, then close
                        // safely rather than retrying an acquisition indefinitely.
                        _operations[id] = durable;
                        _decision = "write_rejected_recovering";
                        _recoverId = id;
                        _pending.reset();
                        _before.reset();
                        return;
                    }
                    ++_failures;
                    _decision = "id_or_payload_conflict";
                    _readback = true;
                    _retryIn = 5000;
                    return;
                }
                _pending.reset();
                _before.reset();
            }
            if (durable.Execution == ExecutionMode::RealGroup &&
                (!_operations.count(id) || _operations.at(id).Revision != durable.Revision))
            {
                LOG_INFO("module", "autonomy_expedition id={} guild={} group={} state={} revision={} age_s={} "
                         "map={} profile_version={} profile={} required_mask={} deadline={} succeeded={} reason={}",
                         id, durable.Guild, durable.Group, OperationStateName(durable.State), durable.Revision,
                         _now >= durable.CreatedAt ? _now - durable.CreatedAt : 0,
                         durable.Route.Map, durable.Route.Version, durable.Route.Profile,
                         durable.Route.RequiredEncounters, durable.Deadline, durable.Succeeded, durable.Reason);
            }
            if (Terminal(durable.State))
            {
                if (durable.Route.IsCatalog() && durable.Route.Valid())
                    _catalogMapCooldown[durable.Route.Map] = _now + _settings.MapCooldownSeconds;
                if (_recoveryLoginOperation == id)
                {
                    _recoveryLogin.Clear();
                    _recoveryLoginAttempts.clear();
                    _recoveryLoginOperation = 0;
                }
                Runtime().Cache().ReleaseOperation(id);
                _createdGroups.erase(id);
                _groupProofReady.erase(id);
                _groupAbsenceReady.erase(id);
                _restartGroups.erase(id);
                _operations.erase(id);
                _decision = durable.Reason;
                if (_recoverId == id)
                    _recoverId = 0;
            }
            else
            {
                _operations[id] = std::move(durable);
                auto const& op = _operations[id];
                if (op.Execution == ExecutionMode::RealGroup && expectedLeases &&
                    !Runtime().Cache().AcquireOperation(id, ParticipantGuids(op)))
                {
                    _decision = "real_operation_recovery_waiting_m1_or_lease_conflict";
                    _recoverId = id;
                }
                if (!_recovered)
                {
                    _recoverId = id;
                    if (op.Execution == ExecutionMode::RealGroup) _restartGroups.insert(id);
                    ++_recoveries;
                }
            }
        }));
}
void OperationRuntime::RecoverNext()
{
    ++_queries;
    _query.emplace(_store.RecoverPage(_recoveryCursor)
                       .WithPreparedCallback(
                           [this](PreparedQueryResult result)
                           {
                               if (!result)
                               {
                                   ++_failures;
                                   _retryIn = 5000;
                                   return;
                               }
                               if (result->Fetch()[0].IsNull())
                               {
                                   _recovered = true;
                                   return;
                               }
                               _recoverId = _recoveryCursor = result->Fetch()[0].Get<uint64>();
                               _readback = true;
                           }));
}
void OperationRuntime::ReadGroup(Operation const& op, bool absence)
{
    ++_queries;
    _age = 0;
    _query.emplace((absence ? _store.GroupAbsent(op) : _store.GroupSnapshot(op))
                       .WithPreparedCallback(
                           [this, op, absence](PreparedQueryResult result)
                           {
                               if (!result || !_operations.count(op.Id) || _operations.at(op.Id).Group != op.Group)
                               {
                                   ++_failures;
                                   _retryIn = 5000;
                                   return;
                               }
                               if (absence)
                               {
                                   if (result->Fetch()[0].Get<uint64>() == 1 && Groups().ParticipantsUngrouped(op))
                                       _groupAbsenceReady.insert(op.Id);
                                   else
                                   {
                                       _decision = "cleanup_waiting_core_group_sql_delete";
                                       _retryIn = 5000;
                                   }
                                   return;
                               }
                               auto live = Groups().Inspect(op.Group);
                               std::set<uint32> committed, authoritative(live.Members.begin(), live.Members.end());
                               bool valid = RealGroupExecutor::Owned(op, live, true);
                               do
                               {
                                   auto* row = result->Fetch();
                                   if (row[0].IsNull() || row[1].IsNull() || row[2].IsNull() ||
                                       row[0].Get<uint32>() != op.Leader || row[2].Get<uint32>() != op.Group)
                                   {
                                       valid = false;
                                       break;
                                   }
                                   valid = valid && committed.insert(row[1].Get<uint32>()).second;
                               } while (result->NextRow());
                               if (valid && committed == authoritative)
                                   _groupProofReady.insert(op.Id);
                               else
                               {
                                   _decision = _now >= op.Deadline ? "manual_core_group_sql_creation_unconfirmed"
                                                                   : "waiting_core_group_sql_creation";
                                   _retryIn = 5000;
                               }
                           }));
}
#if AUTONOMY_DC_BRIDGE
bool OperationRuntime::Authorize(DcAutonomy::Permit const& p, bool consume)
{
    if (!OnWorldThread() || !_permit || !DcAutonomy::Same(p, *_permit) || p.owner != _providerIdentity ||
        !_settings.Enabled || _settings.DryRun || !_settings.AssembleGroups || !_settings.TrustedDungeon ||
        _settings.KillSwitch || !_operations.count(p.operation))
        return false;
    auto const& op = _operations.at(p.operation);
    if (!op.Route.Valid() || p.profileVersion != op.Route.Version || p.profile != op.Route.Profile ||
        p.map != op.Route.Map || p.difficulty != 0 || p.realmExpansion != op.Route.RealmExpansion ||
        p.realmExpansion != _settings.RealmMaxExpansion)
        return false;
    if (op.Execution != ExecutionMode::RealGroup || !op.GroupConfirmed || op.Group != p.group ||
        op.Leader != p.leader || Terminal(op.State) || op.State == OperationState::Closing ||
        op.State == OperationState::Recovering || _now >= op.Deadline || _now >= op.LeaseUntil ||
        (_permitConsumed && _runDeadline && _now >= _runDeadline) || !Validate(op))
        return false;
    auto guids = ParticipantGuids(op);
    if (!std::equal(guids.begin(), guids.end(), p.members.begin()))
        return false;
    if (!_permitConsumed && (p.revision != op.Revision || p.expires <= _now))
        return false;
    if (consume)
    {
        if (_permitConsumed)
            return false;
        _permitConsumed = true;
        // Freeze the active-run budget at start. The proposal's immutable
        // absolute cap still bounds assembly + execution. The provider checks
        // this authorization on every world update, even while SQL is pending.
        _runDeadline = ActiveRunDeadline(_now, op.Deadline, _settings.RunSeconds);
        LOG_INFO("module", "autonomy_expedition_start id={} guild={} group={} map={} instance={} run={} deadline={}",
                 op.Id, op.Guild, op.Group, p.map, p.instance, p.nonce, _runDeadline);
    }
    return true;
}
#endif
bool OperationRuntime::AuthorizeRecoveryLogin(uint32 guid)
{
    if (!OnWorldThread() || !_opened || !_settings.AutoExit || !Runtime().RecoveryLoginAvailable() ||
        !_recoveryLogin.Operation() || guid != _recoveryLogin.Guid())
        return false;
    auto const now = std::max(_now, _clock ? _clock() : static_cast<uint64>(std::time(nullptr)));
    if (_recoveryLogin.Expired(now))
        return false;
    auto it = _operations.find(_recoveryLogin.Operation());
    if (it == _operations.end() || it->second.State != OperationState::Closing ||
        _restartGroups.count(it->first) || !ManagedGuilds(it->second, true) ||
        !Groups().RecoveryCandidate(it->second, guid))
        return false;
    auto object = ObjectGuid::Create<HighGuid::Player>(guid);
    return _recoveryLogin.Allow(guid, now, PlayerbotHolder::HasPendingBotLogin(object));
}

bool OperationRuntime::RecoverOfflineMember(Operation const& op)
{
    if (!_settings.AutoExit || RecoveryLoginOwner != this || !Runtime().RecoveryLoginAvailable() ||
        op.State != OperationState::Closing || !op.GroupConfirmed || _restartGroups.count(op.Id))
        return false;
    if (_recoveryLoginOperation != op.Id)
    {
        _recoveryLogin.Clear();
        _recoveryLoginAttempts.clear();
        _recoveryLoginOperation = op.Id;
    }
    if (auto guid = _recoveryLogin.Guid())
    {
        // Never supersede an outstanding SQL login. After expiry the
        // materialization veto refuses it; the holder owns its disposal.
        auto object = ObjectGuid::Create<HighGuid::Player>(guid);
        if (PlayerbotHolder::HasPendingBotLogin(object))
        {
            _decision = _recoveryLogin.Expired(_now) ? "cleanup_login_expired_waiting_holder" : "cleanup_login_pending";
            return true;
        }
        if (!_recoveryLogin.Expired(_now) && Groups().RecoveryCandidate(op, guid))
        {
            _decision = "cleanup_login_retry_backoff";
            return true;
        }
        _recoveryLogin.Clear();
    }
    bool exhausted = false;
    for (auto const& member : op.Members)
    {
        if (!Groups().RecoveryCandidate(op, member.Guid))
            continue;
        auto object = ObjectGuid::Create<HighGuid::Player>(member.Guid);
        if (PlayerbotHolder::HasPendingBotLogin(object))
        {
            // Cannot authorize a request that we did not initiate.
            _decision = "cleanup_waiting_foreign_pending_login";
            return true;
        }
        auto& attempts = _recoveryLoginAttempts[member.Guid];
        if (attempts >= 3)
        {
            exhausted = true;
            continue;
        }
        ++attempts;
        _recoveryLogin.Begin(op.Id, member.Guid, _now + 30);
        // Single synchronous ingress on the world thread, masterAccountId=0.
        // The existing holder checks the veto before creating botLoading.
        sRandomPlayerbotMgr.AddPlayerBot(object, 0);
        _recoveryLogin.FinishIssuance();
        LOG_INFO("module", "autonomy_expedition_cleanup_login id={} guild={} guid={} attempt={}",
                 op.Id, op.Guild, member.Guid, attempts);
        _decision = "cleanup_login_requested";
        return true;
    }
    if (exhausted)
        _decision = "cleanup_login_retry_budget_exhausted";
    return exhausted;
}

Operation OperationRuntime::CloseReal(Operation const& current)
{
    Operation next = current;
    // Restore local ownership before examining/changing anything after restart.
    if (!Runtime().Cache().AcquireOperation(current.Id, ParticipantGuids(current)))
    {
        _decision = "recovery_waiting_for_m1_or_lease_conflict";
        return next;
    }
    if (!current.Group && _createdGroups.count(current.Id))
    {
        next.Group = _createdGroups.at(current.Id);
        next.State = OperationState::Closing;
        next.Reason = "reconcile_local_core_group_receipt";
        return next;
    }
    bool stopped = true;
#if AUTONOMY_DC_BRIDGE
    if (_permit && _permit->operation == current.Id && _permitConsumed)
    {
        auto* bridge = DcAutonomy::GetExecutor();
        if (bridge)
            _lastDungeonStatus = bridge->stop(*_permit);
        stopped = bridge && DcAutonomy::Matches(_lastDungeonStatus, *_permit) && _lastDungeonStatus.quiescent;
    }
#endif
    auto live = Groups().Inspect(current.Group);
    if (_restartGroups.count(current.Id) && current.Group && live.Id)
    {
        _decision = "manual_restart_group_ownership_reconciliation";
        return next;
    }
    if (live.Id && !ManagedGuilds(current, true))
    {
        _decision = "manual_cleanup_guild_ownership_changed_or_unknown";
        return next;
    }
    if (current.Group && !current.GroupConfirmed && !_restartGroups.count(current.Id))
    {
        if (_groupProofReady.erase(current.Id))
        {
            next.GroupConfirmed = true;
            next.State = OperationState::Closing;
            next.Reason = "durable_core_group_confirmed_for_cleanup";
        }
        else if (live.Id)
            ReadGroup(current, false);
        else
            _decision = "manual_core_creation_not_confirmed_before_group_loss";
        return next;
    }
    // A disconnected leader can prevent the stop receipt itself. Re-login
    // is permitted only with durable CLOSING, all leases and local ownership;
    // no executor can resume because its authorization also rejects CLOSING.
    if (live.Id && current.GroupConfirmed && _settings.AutoExit)
    {
        if (current.State != OperationState::Closing && !stopped)
        {
            next.State = OperationState::Closing;
            next.Reason = "reconcile_executor_stop";
            return next;
        }
        if (RecoverOfflineMember(current))
            return next;
    }
    if (!stopped)
    {
        _decision = "cleanup_pending_dungeon_executor_stop";
        return next;
    }
    // Partial entry has no consumed executor permit. Only a process-local
    // normal portal receipt can authorize its own exact temporary-instance exit.
    if (_settings.AutoExit && live.Id && current.State == OperationState::Closing
#if AUTONOMY_DC_BRIDGE
        && !(_permit && _permitConsumed && _permit->operation == current.Id)
#endif
        && !_restartGroups.count(current.Id))
    {
        if (auto reason = Groups().PrepareEntryCleanup(current))
        {
            auto outcome = reason->empty() ? "partial_entry_exit_confirmed" : *reason;
            if (_lastExitOperation != current.Id || _lastExitReason != outcome)
            {
                _lastExitOperation = current.Id;
                _lastExitReason = outcome;
                LOG_INFO("module", "autonomy_expedition_entry_cleanup id={} guild={} outcome={}",
                         current.Id, current.Guild, outcome);
            }
            if (!reason->empty())
            {
                _decision = *reason;
                return next;
            }
        }
    }
#if AUTONOMY_DC_BRIDGE
    // Only the exact consumed and quiescent executor permit authorizes
    // evacuation. A recovered group without a process-local receipt is not
    // eligible, nor is a merely proposed/partially entered group.
    if (_settings.AutoExit && live.Id && _permit && _permitConsumed &&
        _permit->operation == current.Id && _permit->group == current.Group)
    {
        if (current.State != OperationState::Closing)
        {
            next.State = OperationState::Closing;
            next.Reason = "reconcile_dungeon_exit";
            return next;
        }
        auto reason = Groups().PrepareDungeonExit(current, _permit->map, _permit->instance);
        auto outcome = reason.empty() ? "exit_confirmed" : reason;
        if (_lastExitOperation != current.Id || _lastExitReason != outcome)
        {
            _lastExitOperation = current.Id;
            _lastExitReason = outcome;
            LOG_INFO("module", "autonomy_expedition_exit id={} guild={} map={} instance={} outcome={}",
                     current.Id, current.Guild, _permit->map, _permit->instance, outcome);
        }
        if (!reason.empty())
        {
            _decision = reason;
            return next;
        }
    }
#endif
    ++_groupCalls;
    auto cleaned = RealGroupExecutor(Groups()).Cleanup(current);
    _decision = cleaned.Reason;
    if (cleaned.Clean)
    {
        if (_groupAbsenceReady.erase(current.Id))
        {
            next.State = current.Succeeded ? OperationState::Completed : OperationState::Cancelled;
            // The journal/terminal row retain the actual run outcome rather
            // than replacing a timeout or encounter failure with "cleaned".
            next.Reason = current.Reason;
            _cooldownUntil = _now + _settings.CooldownSeconds;
        }
        else
            ReadGroup(current, true);
    }
    else if (current.State != OperationState::Closing)
    {
        next.State = OperationState::Closing;
        next.Reason = cleaned.Reason;
    }
    return next;
}
void OperationRuntime::RecordEntry(Operation const& op, std::string const& reason)
{
    _decision = reason;
    if (_lastEntryOperation != op.Id || _lastEntryReason != reason)
    {
        _lastEntryOperation = op.Id;
        _lastEntryReason = reason;
        LOG_INFO("module", "autonomy_expedition_entry id={} guild={} group={} outcome={}",
                 op.Id, op.Guild, op.Group, reason);
    }
}

Operation OperationRuntime::AdvanceReal(Operation const& current, bool recovering)
{
    Operation next = current;
    auto change = [&](OperationState state, std::string reason)
    {
        next.State = state;
        if (state == OperationState::Closing)
        {
            _lastRealOperation = current.Id;
            _lastRealReason = reason;
#if AUTONOMY_DC_BRIDGE
            if (_permit && _permit->operation == current.Id && _permitConsumed)
                LOG_INFO("module", "autonomy_expedition_stop id={} guild={} map={} instance={} run={} "
                         "encounters_mask={} required_mask={} objectives={} reason={}", current.Id, current.Guild,
                         _permit->map, _permit->instance, _permit->nonce, _lastDungeonStatus.encounters,
                         _lastDungeonStatus.requiredEncounters, _lastDungeonStatus.objectives, reason);
#endif
        }
        next.Reason = std::move(reason);
    };
    bool enabled = _settings.Enabled && !_settings.DryRun && _settings.AssembleGroups && !_settings.KillSwitch;
    bool closing =
        recovering || current.State == OperationState::Closing || current.State == OperationState::Recovering;
    bool runExpired = false;
#if AUTONOMY_DC_BRIDGE
    runExpired = _permit && _permitConsumed && _permit->operation == current.Id &&
                 _runDeadline && _now >= _runDeadline;
#endif
    if (!closing && runExpired)
        change(OperationState::Closing, "dungeon_hard_run_timeout");
    else if (!closing && (!enabled || _now >= current.Deadline || _now >= current.LeaseUntil))
        change(OperationState::Closing, enabled ? "real_operation_timeout" : "real_feature_disabled");
    else if (closing)
        next = CloseReal(current);
    else if (current.State == OperationState::Assembling && current.GroupConfirmed &&
             Groups().EntryStarted(current) && (!_settings.AutoEntry || !_settings.TrustedDungeon))
        change(OperationState::Closing, "dungeon_entry_disabled");
    else if (current.State == OperationState::Assembling && current.GroupConfirmed &&
             _now >= current.CreatedAt + _settings.AssemblySeconds)
        change(OperationState::Closing, "real_assembly_or_colocation_timeout");
    else if (current.State == OperationState::Assembling && current.GroupConfirmed && _settings.AutoEntry &&
             ManagedGuilds(current) && Groups().EntryTransferPending(current))
        RecordEntry(current, "dungeon_entry_waiting_transfer_ack");
    else if (!Validate(current))
        change(OperationState::Closing, "real_participant_or_group_changed");
    else if (current.State == OperationState::Proposed)
        change(OperationState::Validated, "real_participants_validated");
    else if (current.State == OperationState::Validated)
        change(OperationState::Reserved, "real_durable_reservations_requested");
    else if (current.State == OperationState::Reserved)
    {
        next.CreationFenced = true;
        _creationAllowed = current.Id; // Usable only after matching SQL readback.
        change(OperationState::Assembling, "real_creation_fenced");
    }
    else if (current.State == OperationState::Assembling)
    {
        if (_now >= current.CreatedAt + _settings.AssemblySeconds)
            change(OperationState::Closing, "real_assembly_or_colocation_timeout");
        else if (!current.Group)
        {
            bool permission = _creationAllowed == current.Id;
            _creationAllowed = 0; // Burn before core API, including partial failures.
            ++_groupCalls;
            auto result = RealGroupExecutor(Groups()).Assemble(current, permission);
            next.Group = result.Group;
            if (result.Group)
                _createdGroups[current.Id] = result.Group;
            change(result.Ready ? OperationState::Assembling : OperationState::Closing, result.Reason);
        }
        else
        {
            auto group = Groups().Inspect(current.Group);
            if (!current.GroupConfirmed)
            {
                if (_groupProofReady.erase(current.Id))
                {
                    next.GroupConfirmed = true;
                    change(OperationState::Assembling, "durable_core_group_confirmed");
                }
                else
                {
                    ReadGroup(current, false);
                    return next;
                }
            }
            else
            {
                _decision = "real_group_ready_waiting_eligible_colocation";
#if AUTONOMY_DC_BRIDGE
                auto* bridge = DcAutonomy::GetExecutor();
                if (!_settings.TrustedDungeon)
                    _decision = "trusted_dungeon_disabled_group_ready";
                else if (!bridge)
                    _decision = "dungeon_adapter_unavailable";
                else if (current.Route.Valid())
                {
                    if (_settings.AutoEntry && !(_permit && _permitConsumed && _permit->operation == current.Id))
                    {
                        auto entry = Groups().PrepareDungeonEntry(current, current.Route.Map, _now);
                        RecordEntry(current, entry.Reason);
                        if (entry.State == EntryState::Failed)
                        {
                            change(OperationState::Closing, entry.Reason);
                            // This early closing return must advance the CAS
                            // revision just like the common epilogue.
                            ++next.Revision;
                            ++next.Attempts;
                            next.ChangedAt = _now;
                            return next;
                        }
                        if (entry.State != EntryState::Ready)
                            return next;
                        group = Groups().Inspect(current.Group);
                    }
                    if (group.Map != current.Route.Map || !group.Instance)
                        return next;
                    if (!_permit || _permit->operation != current.Id || (!_permitConsumed && _now >= _permit->expires))
                    {
                        DcAutonomy::Permit p;
                        p.profileVersion = current.Route.Version;
                        p.profile = current.Route.Profile;
                        p.realmExpansion = current.Route.RealmExpansion;
                        p.owner = _providerIdentity;
                        p.operation = current.Id;
                        p.revision = current.Revision;
                        p.nonce = _ids();
                        if (!p.nonce)
                            p.nonce = 1;
                        p.expires = _now + 10;
                        p.group = current.Group;
                        p.leader = current.Leader;
                        p.map = current.Route.Map;
                        p.difficulty = 0;
                        p.instance = group.Instance;
                        auto guids = ParticipantGuids(current);
                        std::copy(guids.begin(), guids.end(), p.members.begin());
                        _permit = p;
                        _permitConsumed = false;
                        _runDeadline = 0;
                    }
                    // An accepted start is never retried. A delayed SQL ack cannot
                    // create another run or consume a second permit.
                    auto status = _permitConsumed ? bridge->status(*_permit) : bridge->start(*_permit);
                    _lastDungeonStatus = status;
                    _decision = status.reason;
                    if (!DcAutonomy::Matches(status, *_permit))
                        change(OperationState::Closing, "dungeon_executor_identity_mismatch");
                    else if (status.state == DcAutonomy::State::Running || status.state == DcAutonomy::State::Paused)
                        change(current.Route.IsCatalog() && status.requiredEncounters != current.Route.RequiredEncounters ?
                            OperationState::Closing : OperationState::Active,
                            current.Route.IsCatalog() && status.requiredEncounters != current.Route.RequiredEncounters ?
                            "catalog_completion_mask_mismatch" : "trusted_dungeon_start_acknowledged");
                    else if (_permitConsumed)
                        change(OperationState::Closing, "trusted_dungeon_start_failed");
                }
#else
                (void)group;
                if (_settings.TrustedDungeon)
                    _decision = "dungeon_adapter_unavailable";
#endif
            }
        }
    }
    else if (current.State == OperationState::Active)
    {
#if AUTONOMY_DC_BRIDGE
        auto* bridge = DcAutonomy::GetExecutor();
        if (!_settings.TrustedDungeon || !bridge || !_permit || _permit->operation != current.Id)
            change(OperationState::Closing, "dungeon_adapter_or_feature_unavailable");
        else
        {
            auto status = bridge->status(*_permit);
            _lastDungeonStatus = status;
            _decision = status.reason;
            if (!DcAutonomy::Matches(status, *_permit))
                change(OperationState::Closing, "dungeon_executor_identity_mismatch");
            else if (DcAutonomy::Terminal(status.state))
            {
                bool complete = current.Route.IsCatalog() ?
                    (current.Route.Valid() && status.requiredEncounters == current.Route.RequiredEncounters &&
                     (status.encounters & current.Route.RequiredEncounters) == current.Route.RequiredEncounters) :
                    DcAutonomy::PilotCompleted(true, status.encounters, status.requiredEncounters);
                next.Succeeded = status.state == DcAutonomy::State::Completed && complete;
                change(OperationState::Closing, status.state == DcAutonomy::State::Completed && !next.Succeeded ?
                    "dungeon_completion_evidence_rejected" : status.reason);
            }
            else if (current.Route.IsCatalog() && status.requiredEncounters != current.Route.RequiredEncounters)
                change(OperationState::Closing, "catalog_completion_mask_mismatch");
            else if (!status.lastProgress ||
                     (_now >= status.lastProgress && _now - status.lastProgress >= _settings.ProgressSeconds))
                change(OperationState::Closing, "dungeon_no_progress_timeout");
        }
#else
        change(OperationState::Closing, "dungeon_adapter_unavailable");
#endif
    }
    else
        change(OperationState::Closing, "unsupported_real_operation_state");
    if (!SameOperation(current, next))
    {
        ++next.Revision;
        ++next.Attempts;
        next.ChangedAt = _now;
    }
    return next;
}
void OperationRuntime::Update(uint32 diff)
{
    if (!OnWorldThread() || !_opened)
        return;
    auto start = std::chrono::steady_clock::now();
    _elapsedMs += diff;
    _now += _elapsedMs / 1000;
    _elapsedMs %= 1000;
    _now = std::max(_now, _clock ? _clock() : static_cast<uint64>(std::time(nullptr)));
    // Absolute leases are never renewed. Local cleanup does not erase M1.
    for (auto const& item : _operations)
        if (item.second.Execution == ExecutionMode::Simulated && _now >= item.second.LeaseUntil)
            Runtime().Cache().ReleaseOperation(item.first);
    if (_pending && _pending->Execution == ExecutionMode::Simulated && _now >= _pending->LeaseUntil)
        Runtime().Cache().ReleaseOperation(_pending->Id);
    _retryIn = diff >= _retryIn ? 0 : _retryIn - diff;
    if (_query || _transaction)
    {
        _age += diff;
        if (_age > 30000)
            _decision = "database_timeout_awaiting_readback";
        if (_query && _query->InvokeIfReady())
            _query.reset();
        if (_transaction && _transaction->InvokeIfReady())
            _transaction.reset();
    }
    else if (_retryIn)
    { /* Backoff only scheduling; callbacks and lease expiry continue. */
    }
    else if (_readback)
    {
        _readback = false;
        _age = 0;
        Read(_pending ? _pending->Id : _recoverId);
    }
    else if (_recoverId && _operations.count(_recoverId))
    {
        auto current = _operations.at(_recoverId);
        auto next = current;
        if (current.Execution == ExecutionMode::RealGroup)
        {
            next = AdvanceReal(current, true);
            if (!SameOperation(current, next)) Save(std::move(next), &current);
            else _retryIn = 5000;
        }
        else if (current.State != OperationState::Recovering)
        {
            next.State = OperationState::Recovering;
            ++next.Revision;
            ++next.Attempts;
            next.ChangedAt = _now;
            next.Reason = "interrupted_simulation";
        }
        else
            next = NextOperation(current, _now, false, false);
        if (current.Execution == ExecutionMode::Simulated) Save(std::move(next), &current);
    }
    else if (!_recovered)
        RecoverNext();
    else if (diff >= _planIn)
    {
        _planIn = _settings.IntervalMs;
#if AUTONOMY_DC_CATALOG
        if (_settings.Enabled && _settings.CatalogDungeons && !_catalogLogged)
            if (auto const* catalog = DcAutonomy::GetCatalog())
            {
                auto profiles = catalog->list(_settings.RealmMaxExpansion);
                _catalogLogged = !profiles.empty();
                for (auto const& p : profiles)
                    LOG_INFO("module", "autonomy_dungeon_catalog map={} name={} profile_version={} min_level={} required_mask={} outcome={}",
                             p.map, p.name, p.version, p.minLevel, p.requiredEncounters,
                             DcAutonomy::CatalogAllowed(p, p.version, p.id, p.map, p.difficulty, _settings.RealmMaxExpansion) ?
                                 "eligible" : (p.reason.empty() ? "realm_or_profile_ineligible" : p.reason));
            }
#endif
        if (!_operations.empty() && (!_planTurn || _operations.size() >= _settings.MaxConcurrent || !_settings.Enabled))
        {
            auto it = _operations.upper_bound(_opCursor);
            if (it == _operations.end())
                it = _operations.begin();
            _opCursor = it->first;
            auto current = it->second;
            // Unready enrollment/ownership is a rejection, never an authority
            // to continue. Every phase independently revalidates participants.
            auto next = current.Execution == ExecutionMode::RealGroup ? AdvanceReal(current) :
                NextOperation(current, _now, _settings.Enabled && !_settings.DryRun, Validate(current));
            if (!SameOperation(current, next)) Save(std::move(next), &current);
            _planTurn = true;
        }
        else if (_settings.Enabled && Guilds().Ready())
        {
            _planTurn = false;
            auto it = Guilds().Intents().upper_bound(_planningGuild);
            if (it == Guilds().Intents().end())
            {
                _planningGuild = 0;
                it = Guilds().Intents().begin();
            }
            if (it != Guilds().Intents().end())
            {
                _planningGuild = it->first;
                auto plan = Plan(it->second.Guild);
                _decision = plan.Reason;
                ++_plannerChecks;
                _eligiblePlans += plan.Complete();
                if (_now >= _nextGuildReport[plan.Guild])
                {
                    _nextGuildReport[plan.Guild] = _now + 60;
                    std::ostringstream rejected;
                    for (auto const& reason : plan.Rejections)
                        rejected << reason.first << '=' << reason.second << ' ';
                    LOG_INFO("module", "autonomy_dungeon_roster guild={} decision={} considered={} tanks={} healers={} "
                                       "dps={} map={} complete={} rejections={}",
                             plan.Guild, plan.Reason, plan.Considered, plan.Tanks, plan.Healers, plan.Dps,
                             plan.Route.Map, plan.Complete(), rejected.str());
                }
                // Progress even if a preferred map denied all selected
                // members. Diagnostics do not advance the selection cursor.
                if (plan.CatalogCursor && !plan.Complete() && _now >= _cooldownUntil && !_settings.DryRun)
                    _lastCatalogMapByGuild[plan.Guild] = plan.CatalogCursor;
                if (plan.Complete() && !_settings.DryRun && !_settings.KillSwitch && _now >= _cooldownUntil &&
                    _operations.size() < _settings.MaxConcurrent &&
                    (!_settings.AssembleGroups || std::none_of(_operations.begin(), _operations.end(),
                        [](auto const& item) { return item.second.Execution == ExecutionMode::RealGroup; })))
                {
                    Operation op;
                    do
                    {
                        op.Id = _ids() & 0x7fffffffffffffffULL;
                    } while (!op.Id || _operations.count(op.Id));
                    op.Guild = plan.Guild;
                    op.Faction = plan.Faction;
                    op.Leader = plan.Leader;
                    op.Members = std::move(plan.Members);
                    if (_settings.AssembleGroups)
                    {
                        op.Execution = ExecutionMode::RealGroup;
                        op.Route = plan.Route;
                        op.Reason = "real_group_proposed";
                        if (op.Route.IsCatalog())
                            _lastCatalogMapByGuild[op.Guild] = op.Route.Map;
                    }
                    op.CreatedAt = op.ChangedAt = _now;
                    op.Deadline = _now + (op.Execution == ExecutionMode::RealGroup ?
                        _settings.RunSeconds + _settings.AssemblySeconds : _settings.TimeoutSeconds);
                    op.LeaseUntil = op.Deadline + (op.Execution == ExecutionMode::RealGroup ?
                        60 : _settings.LeaseSeconds - _settings.TimeoutSeconds);
                    if (Validate(op, false) && Runtime().Cache().AcquireOperation(op.Id, ParticipantGuids(op)))
                    {
                        ++_proposals;
                        Save(std::move(op), nullptr);
                    }
                    else
                    {
                        ++_conflicts;
                        _decision = "reservation_conflict";
                    }
                }
            }
        }
    }
    else
        _planIn -= diff;
    if (_settings.Enabled)
    {
        if (diff >= _refreshIn)
        {
            _refreshIn = 1000;
            Refresh();
        }
        else
            _refreshIn -= diff;
    }
    if (_settings.Enabled && _now >= _nextSchedulerReport)
    {
        _nextSchedulerReport = _now + 60;
        LOG_INFO("module", "autonomy_dungeon_scheduler recovered={} guild_ready={} snapshots={} complete_guilds={} "
                           "checks={} eligible_plans={} proposals={} active={} pending={} cooldown_s={} decision={}",
                 _recovered, Guilds().Ready(), _roster.size(), _completeGuilds.size(), _plannerChecks,
                 _eligiblePlans, _proposals, _operations.size(), bool(_pending),
                 _cooldownUntil > _now ? _cooldownUntil - _now : 0, _decision);
    }
    ++_ticks;
    _lastTickUs =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    _maxTickUs = std::max(_maxTickUs, _lastTickUs);
}
void OperationRuntime::Stop()
{
    if (!OnWorldThread())
        return;
    // Drain already queued SQL. Unacknowledged intents are recovered next boot;
    // shutdown never waits synchronously for a newly requested game mutation.
    _recoveryLogin.Clear();
    _recoveryLoginAttempts.clear();
    _recoveryLoginOperation = 0;
    if (RecoveryLoginOwner == this)
    {
        RecoveryLoginOwner = nullptr;
        Runtime().UnregisterRecoveryLoginAuthorizer(&AuthorizeOperationRecoveryLogin);
    }
    _query.reset();
    _transaction.reset();
    _store.Close();
    for (auto const& item : _operations)
        Runtime().Cache().ReleaseOperation(item.first);
    if (_pending)
        Runtime().Cache().ReleaseOperation(_pending->Id);
    _pending.reset();
    _before.reset();
#if AUTONOMY_DC_BRIDGE
    OperationRuntime* expected = this;
    BridgeOwnerRuntime.compare_exchange_strong(expected, nullptr);
    _permit.reset();
    _permitConsumed = false;
    _runDeadline = 0;
#endif
    _creationAllowed = 0;
    _restartGroups.clear();
    _groupProofReady.clear();
    _groupAbsenceReady.clear();
    _createdGroups.clear();
    _operations.clear();
    _roster.clear();
    _completeGuilds.clear();
    _refreshGuids.clear();
    _refreshAt = 0;
    _opened = false;
    _recovered = false;
    _readback = false;
    _recoverId = 0;
}
std::string OperationRuntime::Diagnose(uint32 guild) const
{
    if (!OnWorldThread())
        return "reason=wrong_world_thread";
    std::ostringstream out;
    out << "operations enabled=" << _settings.Enabled << " dry_run=" << _settings.DryRun
        << " assembly=" << (_settings.AssembleGroups ? "real" : "simulated")
        << " store=" << _opened << " recovered=" << _recovered << " snapshots=" << _roster.size()
        << " operations=" << _operations.size() << " pending_write=" << bool(_pending) << " queries=" << _queries
        << " writes=" << _writes << " failures=" << _failures << " lease_conflicts=" << _conflicts
        << " group_checks=" << _groupCalls << " real_gate=" << _settings.AssembleGroups
        << " auto_exit=" << _settings.AutoExit << " auto_entry=" << _settings.AutoEntry << " inn_rendezvous=" << _settings.InnRendezvous
        << " catalog_dungeons=" << _settings.CatalogDungeons
        << " trusted_gate=" << _settings.TrustedDungeon << " kill_switch=" << _settings.KillSwitch
        << " pilot_profile=" << _settings.PilotProfile << " pilot_guild=" << _settings.PilotGuild
        << " realm_max_expansion=" << _settings.RealmMaxExpansion
        << " last_real_id=" << _lastRealOperation << " last_real_reason=" << _lastRealReason
        << " last_entry_id=" << _lastEntryOperation << " last_entry_reason=" << _lastEntryReason
        << " cleanup_login_guid=" << _recoveryLogin.Guid()
        << " last_exit_id=" << _lastExitOperation << " last_exit_reason=" << _lastExitReason
        << " recoveries=" << _recoveries << " ticks=" << _ticks << " last_tick_us=" << _lastTickUs
        << " max_tick_us=" << _maxTickUs << " decision=" << _decision;
    uint32 reserved = 0;
    for (auto const& item : _operations)
    {
        auto const& op = item.second;
        for (auto guid : ParticipantGuids(op))
            reserved += Runtime().Cache().OperationOwner(guid) == op.Id;
        out << " [id=" << op.Id << " guild=" << op.Guild << " state=" << OperationStateName(op.State)
            << " mode=" << (op.Execution == ExecutionMode::RealGroup ? "REAL" : "SIMULATED")
            << " group=" << op.Group << " map=" << op.Route.Map << " profile=" << op.Route.Profile
            << " profile_version=" << op.Route.Version << " creation_fenced=" << op.CreationFenced << " group_sql_confirmed=" << op.GroupConfirmed
            << " age_s=" << (_now >= op.CreatedAt ? _now - op.CreatedAt : 0) << " reason=" << op.Reason << ']';
    }
    if (_pending)
    {
        if (!_operations.count(_pending->Id))
            for (auto guid : ParticipantGuids(*_pending))
                reserved += Runtime().Cache().OperationOwner(guid) == _pending->Id;
        out << " [pending_id=" << _pending->Id << " state=" << OperationStateName(_pending->State)
            << " outcome=awaiting_durable_readback]";
    }
    out << " reserved=" << reserved;
#if AUTONOMY_DC_BRIDGE
    out << " dc_state=" << DcAutonomy::StateName(_lastDungeonStatus.state)
        << " dc_run_deadline=" << _runDeadline
        << " dc_operation=" << _lastDungeonStatus.operation << " dc_run=" << _lastDungeonStatus.run
        << " dc_map=" << _lastDungeonStatus.map << " dc_instance=" << _lastDungeonStatus.instance
        << " dc_encounters=" << _lastDungeonStatus.encounters
        << " dc_required_encounters=" << _lastDungeonStatus.requiredEncounters
        << " dc_quiescent=" << _lastDungeonStatus.quiescent << " dc_reason=" << _lastDungeonStatus.reason;
#endif
    if (guild)
    {
        auto plan = Plan(guild);
        uint32 online = 0, equipment = 0, professions = 0;
        for (auto const& item : _roster)
            if (item.second.Guild == guild)
            {
                online += item.second.Online;
                equipment += item.second.EquipmentKnown;
                professions += !item.second.Professions.empty();
            }
        // Recheck selected members without refreshing/queuing the cache. A
        // command must not describe a stale former bot as ready right now.
        for (auto const& member : plan.Members)
        {
            auto current = Observe(member.Guid, member.Guild, true);
            auto reason = RosterRejection(current, _settings.Rules, guild, plan.Faction, _now);
            if (reason.empty() && current.Role != member.Role)
                reason = "role_changed";
            if (!reason.empty())
            {
                ++plan.Rejections[reason];
                plan.Reason = "selected_members_changed_refresh_required";
            }
        }
        out << " guild=" << guild << " tanks=" << plan.Tanks << " healers=" << plan.Healers << " dps=" << plan.Dps
            << " plan=" << plan.Reason << " selected_map=" << plan.Route.Map
            << " online_snapshots=" << online << " equipment_known=" << equipment
            << " profession_capable=" << professions;
        for (auto const& reason : plan.Rejections)
            out << " reject_" << reason.first << '=' << reason.second;
        if (plan.Complete() && Guilds().Ready())
            for (auto const& m : plan.Members)
                out << " [member=" << m.Guid << " role=" << RoleName(m.Role) << ']';
    }
    return out.str() + "; template readiness only; target dungeon access/locks unverified; nothing_queued";
}
}  // namespace PlayerbotAutonomy
