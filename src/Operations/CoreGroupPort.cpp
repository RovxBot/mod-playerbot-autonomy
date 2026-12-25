#include "RealGroupExecutor.h"
#include "DungeonBridge.h"

#if __has_include("Group.h") && __has_include("TC9Sidecar.h")
#include "CharacterCache.h"
#include "DBCStores.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GroupScript.h"
#include "InstanceSaveMgr.h"
#include "Item.h"
#include "LFGMgr.h"
#include "Map.h"
#include "MapMgr.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Persistence/EnrollmentRuntime.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "TC9Sidecar.h"
#include "WorldSessionMgr.h"
#include "WorldSession.h"
#include "WorldPacket.h"
#include "Opcodes.h"
#include <atomic>
#include <cmath>
#include <mutex>

namespace PlayerbotAutonomy
{
namespace
{
Player* Find(uint32 guid) { return ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid)); }
bool Controlled(Player* p)
{
    auto* ai = p ? GET_PLAYERBOT_AI(p) : nullptr;
    if (!p || !ai || !p->GetSession() || p->IsGameMaster() || IsRealPlayer(p) || IsSelfBot(p) ||
        ai->HasGameClientMaster() || sWorldSessionMgr->FindSession(p->GetSession()->GetAccountId()) ||
        !sRandomPlayerbotMgr.IsDedicatedRandomAccount(p->GetSession()->GetAccountId()) ||
        sRandomPlayerbotMgr.GetPlayerBot(p->GetGUID()) != p)
        return false;
    auto r = Runtime().Cache().Get(p->GetGUID().GetCounter());
    return r.IdentityValid && r.State == EnrollmentState::Persistent && r.AccountIsRandomBot &&
           r.Account == p->GetSession()->GetAccountId() && r.Guild == p->GetGuildId();
}
bool Bound(Player* p)
{
    for (uint8 d = 0; d < MAX_DIFFICULTY; ++d)
        if (!sInstanceSaveMgr->PlayerGetBoundInstances(p->GetGUID(), Difficulty(d)).empty())
            return true;
    return false;
}
// A normal group leave removes nonpermanent bindings. Only bindings acquired
// for this exact operation's instance can be eligible for that ordinary core
// path: admission and Add require no prior binds, and a confirmed exit proves
// the original group/members/lease and exact instance. Never unbind directly.
struct ExitEvidence
{
    uint64 Operation = 0;
    uint32 Map = 0, Instance = 0;
};
struct EntryEvidence
{
    ExitEvidence Exit;
    uint32 Trigger = 0, SourceMap = 0;
    std::map<uint32, unsigned> Moves, Requests;
    std::map<uint32, uint64> NextMove, NextRequest;
};
constexpr float LocalEntranceRange = 150.0f;
bool OnlyRunBinds(Player* p, ExitEvidence const& exit)
{
    for (uint8 d = 0; d < MAX_DIFFICULTY; ++d)
        for (auto const& item : sInstanceSaveMgr->PlayerGetBoundInstances(p->GetGUID(), Difficulty(d)))
        {
            auto const& bind = item.second;
            if (!exit.Operation || !exit.Instance || d != DUNGEON_DIFFICULTY_NORMAL || item.first != exit.Map ||
                bind.perm || bind.extended || !bind.save || bind.save->GetMapId() != exit.Map ||
                bind.save->GetInstanceId() != exit.Instance || bind.save->GetDifficulty() != DUNGEON_DIFFICULTY_NORMAL)
                return false;
        }
    return true;
}
class CoreGroupPort final : public GroupPort
{
public:
    void ConfigurePilot(uint32 id, uint32 realmExpansion) override
    {
        _pilot = id;
        _realmExpansion = realmExpansion;
    }
    std::string PilotAdmission(Player* p) const
    {
#if AUTONOMY_DC_BRIDGE
        auto const* profile = DcAutonomy::FindPilot(DcAutonomy::PilotVersion, _pilot);
        if (!profile || !DcAutonomy::PilotAllowed(profile->version, profile->id, profile->map,
                                                profile->difficulty, _realmExpansion))
            return "unsupported_pilot_or_realm_progression";
        if (!DcAutonomy::PilotEligible(*profile, _realmExpansion, p->GetLevel(),
                                       GET_PLAYERBOT_AI(p)->GetEquipGearScore(p)))
            return "pilot_level_or_equipment_ineligible";
        if (!DcAutonomy::PilotEquipmentReady(p, INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND,
                                             EQUIPMENT_SLOT_START, EQUIPMENT_SLOT_END))
            return "pilot_equipment_missing_or_broken";
        // Calls the core's normal access policy, including script hooks and
        // progression requirements. It grants no missing access requirement.
        if (sMapMgr->PlayerCannotEnter(profile->map, p, true) != Map::CAN_ENTER)
            return "pilot_ordinary_instance_access_denied";
        return "";
#else
        (void)p;
        return "dungeon_profile_provider_unavailable";
#endif
    }
    void Changed(uint32 id, uint32 member = 0)
    {
        if (!_trackedCount.load(std::memory_order_acquire))
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        auto it = _tracked.find(id);
        if (it != _tracked.end() && !(id == _addingGroup && member && member == _addingMember))
        {
            it->second = false;
            _exits.erase(id);
            _exitAttempts.erase(id);
            _entries.erase(id);
        }
    }
    void Gone(uint32 id)
    {
        if (!_trackedCount.load(std::memory_order_acquire))
            return;
        std::lock_guard<std::mutex> lock(_mutex);
        _tracked.erase(id);
        _exits.erase(id);
        _exitAttempts.erase(id);
        _entries.erase(id);
        _trackedCount.store(_tracked.size(), std::memory_order_release);
    }
    std::string Admission(Operation const& op) const override
    {
        if (sToCloud9Sidecar->ClusterModeEnabled())
            return "cluster_group_lifecycle_unsupported";
        unsigned tanks = 0, heals = 0, dps = 0;
        std::set<uint32> guids;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!Controlled(p) || !guids.insert(m.Guid).second || !p->IsInWorld() || !p->IsAlive() || p->IsInCombat() ||
                p->IsBeingTeleported() || p->IsInFlight() || !p->GetMap() || p->GetMap()->IsDungeon() ||
                p->GetGroup() || p->GetOriginalGroup() || p->GetGroupInvite() || p->InBattleground() || p->InArena() ||
                p->InBattlegroundQueue() || sLFGMgr->GetState(p->GetGUID()) != lfg::LFG_STATE_NONE ||
                Runtime().Cache().OperationOwner(m.Guid) != op.Id)
                return "assembly_live_identity_or_activity_conflict";
            if (Bound(p))
                return "existing_instance_binding_group_join_would_reset";
            if (p->GetDungeonDifficulty() != DUNGEON_DIFFICULTY_NORMAL ||
                p->GetRaidDifficulty() != RAID_DIFFICULTY_10MAN_NORMAL)
                return "existing_difficulty_would_be_changed";
            auto rejection = PilotAdmission(p);
            if (!rejection.empty())
                return rejection;
            if (p->GetTeamId() != op.Faction || p->GetGuildId() != m.Guild || m.Guild != op.Guild ||
                p->GetSession()->GetAccountId() != m.Account)
                return "assembly_identity_changed";
            tanks += m.Role == CombatRole::Tank;
            heals += m.Role == CombatRole::Healer;
            dps += m.Role == CombatRole::Dps;
            if (m.Guid == op.Leader && m.Role != CombatRole::Tank)
                return "leader_not_selected_tank";
        }
        return guids.size() == 5 && guids.count(op.Leader) && tanks == 1 && heals == 1 && dps == 3
                   ? ""
                   : "invalid_five_member_roles";
    }
    GroupEvidence Inspect(uint32 id) const override
    {
        GroupEvidence e;
        auto* group = id ? sGroupMgr->GetGroupByGUID(id) : nullptr;
        if (!group)
            return e;
        e.Id = id;
        e.Leader = group->GetLeaderGUID().GetCounter();
        e.Normal = !sToCloud9Sidecar->ClusterModeEnabled() && !group->isRaidGroup() && !group->isLFGGroup() &&
                   !group->isBGGroup() && group->GetDungeonDifficulty() == DUNGEON_DIFFICULTY_NORMAL;
        e.SafeControl = e.SafeToDisband = true;
        ExitEvidence exit;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto tracked = _tracked.find(id);
            e.SafeControl = tracked != _tracked.end() && tracked->second;
            auto ready = _exits.find(id);
            if (e.SafeControl && ready != _exits.end())
                exit = ready->second;
        }
        bool first = true, colocated = true;
        for (auto const& slot : group->GetMemberSlots())
        {
            auto guid = slot.guid.GetCounter();
            e.Members.push_back(guid);
            auto* p = Find(guid);
            e.SafeControl = e.SafeControl && Controlled(p) && p->GetGroup() == group && !p->GetOriginalGroup() &&
                            p->IsInWorld() && p->IsAlive() && !p->IsBeingTeleported() && !p->IsInFlight() &&
                            !p->InBattlegroundQueue() && sLFGMgr->GetState(p->GetGUID()) == lfg::LFG_STATE_NONE;
            if (first && p)
            {
                e.Map = p->GetMapId();
                e.Instance = p->GetInstanceId();
                first = false;
            }
            if (!p || p->GetMapId() != e.Map || p->GetInstanceId() != e.Instance)
                colocated = false;
            e.SafeToDisband = e.SafeToDisband && p && p->IsInWorld() && p->IsAlive() && !p->IsInCombat() &&
                              !p->IsBeingTeleported() && p->GetMap() && !p->GetMap()->IsDungeon() &&
                              (!exit.Operation ? !Bound(p) :
                               Runtime().Cache().OperationOwner(guid) == exit.Operation && OnlyRunBinds(p, exit));
        }
        if (!colocated)
            e.Map = e.Instance = 0;
        return e;
    }
    uint32 Create(uint32 leader) override
    {
        auto* p = Find(leader);
        if (!Controlled(p) || p->GetGroup() || sToCloud9Sidecar->ClusterModeEnabled())
            return 0;
        auto* group = new Group();
        if (!group->Create(p))
        {
            delete group;
            return 0;
        }
        sGroupMgr->AddGroup(group);
        auto id = group->GetGUID().GetCounter();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _tracked[id] = true;
            _exits.erase(id);
            _exitAttempts.erase(id);
            _entries.erase(id);
            _trackedCount.store(_tracked.size(), std::memory_order_release);
        }
        return id;
    }
    bool Add(Operation const& op, RosterMember const& m) override
    {
        auto id = op.Group;
        auto member = m.Guid;
        auto* group = sGroupMgr->GetGroupByGUID(id);
        auto* p = Find(member);
        if (!group || group->GetMembersCount() >= 5 || !Controlled(p) || p->GetGroup() || p->GetOriginalGroup() ||
            p->GetGroupInvite() || Bound(p) || !p->IsInWorld() || !p->IsAlive() || p->IsInCombat() ||
            p->IsBeingTeleported() || p->IsInFlight() || !p->GetMap() || p->GetMap()->IsDungeon() ||
            p->InBattleground() || p->InArena() || p->InBattlegroundQueue() ||
            sLFGMgr->GetState(p->GetGUID()) != lfg::LFG_STATE_NONE ||
            p->GetDungeonDifficulty() != DUNGEON_DIFFICULTY_NORMAL ||
            p->GetRaidDifficulty() != RAID_DIFFICULTY_10MAN_NORMAL || p->GetTeamId() != op.Faction ||
            p->GetSession()->GetAccountId() != m.Account || p->GetGuildId() != m.Guild ||
            Runtime().Cache().OperationOwner(member) != op.Id)
            return false;
        if (!PilotAdmission(p).empty())
            return false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _addingGroup = id;
            _addingMember = member;
        }
        bool added = group->AddMember(p);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _addingGroup = _addingMember = 0;
        }
        return added;
    }
    bool EntryStarted(Operation const& op) const override { return EntryReceipt(op).has_value(); }

    bool EntryTransferPending(Operation const& op) const override
    {
        auto entry = EntryReceipt(op);
        if (!entry || !EntryIdentity(op))
            return false;
        bool pending = false;
        for (auto const& member : op.Members)
        {
            auto* p = Find(member.Guid);
            if (!p->IsAlive() || p->IsInFlight())
                return false;
            if (p->IsBeingTeleported() || !p->IsInWorld())
            {
                if (!entry->Requests.count(member.Guid))
                    return false;
                pending = true;
            }
        }
        return pending;
    }

    EntryResult PrepareDungeonEntry(Operation const& op, uint32 map, uint64 now) override
    {
        auto fail = [](std::string reason) { return EntryResult{EntryState::Failed, std::move(reason)}; };
        auto wait = [](std::string reason) { return EntryResult{EntryState::Waiting, std::move(reason)}; };
        if (op.State != OperationState::Assembling || !map || !EntryIdentity(op))
            return fail("entry_owned_group_or_member_changed");
#if AUTONOMY_DC_BRIDGE
        auto const* profile = DcAutonomy::FindPilot(DcAutonomy::PilotVersion, _pilot);
        if (!profile || profile->map != map ||
            !DcAutonomy::PilotAllowed(profile->version, profile->id, profile->map, profile->difficulty, _realmExpansion))
            return fail("entry_profile_or_progression_denied");
#else
        return fail("entry_profile_provider_unavailable");
#endif
        auto prior = EntryReceipt(op);
        EntryEvidence entry;
        if (prior)
        {
            entry = *prior;
            if (entry.Exit.Map != map)
                return fail("entry_profile_changed");
        }
        else
        {
            // All five must be unbound and already within local approach range
            // of ONE loaded outdoor entrance. Ambiguous or missing entrances
            // fail instead of guessing a path, trigger, or dungeon destination.
            for (auto const& m : op.Members)
            {
                auto* p = Find(m.Guid);
                if (!p->IsAlive() || !p->IsInWorld() || p->IsBeingTeleported() ||
                    p->IsInFlight() || !p->GetMap() || p->GetMap()->IsDungeon() ||
                    p->GetTransport() || p->GetVehicle() || Bound(p))
                    return fail("entry_initial_member_not_outside_unbound");
            }
            auto source = sMapStore.LookupEntry(Find(op.Leader)->GetMapId());
            if (!source || source->Instanceable())
                return fail("entry_source_not_outdoor_map");
            for (auto const& portal : sObjectMgr->GetAllAreaTriggerTeleports())
            {
                if (portal.second.target_mapId != map || !portal.first)
                    continue;
                auto const* trigger = sObjectMgr->GetAreaTrigger(portal.first);
                if (!trigger || trigger->map != Find(op.Leader)->GetMapId() ||
                    !std::isfinite(trigger->x) || !std::isfinite(trigger->y) || !std::isfinite(trigger->z))
                    continue;
                bool local = true;
                for (auto const& m : op.Members)
                {
                    auto* p = Find(m.Guid);
                    auto distance = p->GetDistance(trigger->x, trigger->y, trigger->z);
                    if (p->GetMapId() != trigger->map || !std::isfinite(distance) || distance > LocalEntranceRange)
                        local = false;
                }
                if (!local)
                    continue;
                if (entry.Trigger)
                    return fail("entry_ambiguous_outdoor_portal");
                entry.Trigger = portal.first;
                entry.SourceMap = trigger->map;
            }
            if (!entry.Trigger)
                return fail("entry_no_local_outdoor_portal");
            entry.Exit = {op.Id, map, 0};
            if (!SaveEntry(op, entry))
                return fail("entry_group_ownership_changed");
        }
        auto const* trigger = sObjectMgr->GetAreaTrigger(entry.Trigger);
        auto const* portal = sObjectMgr->GetAreaTriggerTeleport(entry.Trigger);
        if (!trigger || !portal || trigger->map != entry.SourceMap || portal->target_mapId != map)
            return fail("entry_portal_changed");
        if (EntryTransferPending(op))
            return wait("dungeon_entry_waiting_transfer_ack");
        unsigned inside = 0;
        if (auto reason = ObserveEntry(op, entry, inside); !reason.empty())
            return fail(reason);
        if (!SaveEntry(op, entry))
            return fail("entry_group_ownership_changed");
        if (inside == op.Members.size())
            return {EntryState::Ready, "dungeon_entry_same_instance_confirmed"};

        // Validate every outside member before issuing any movement or portal
        // packet. Living, noncombat, actual ordinary admission only.
        bool allAtPortal = true;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!p->IsAlive() || p->IsInCombat() || p->IsInFlight() || p->GetTransport() || p->GetVehicle())
                return fail("entry_member_dead_combat_or_transport");
            if (p->GetMap()->IsDungeon())
                continue;
            auto distance = p->GetDistance(trigger->x, trigger->y, trigger->z);
            if (p->GetMapId() != entry.SourceMap || !std::isfinite(distance) || distance > LocalEntranceRange)
                return fail("entry_member_outside_local_approach");
            if (auto reason = PilotAdmission(p); !reason.empty())
                return fail(reason);
            allAtPortal = allAtPortal && p->IsInAreaTriggerRadius(trigger);
        }
        if (!allAtPortal)
        {
            // Same core mmap-backed path-generating MovePoint primitive as
            // Playerbots' ReachAreaTriggerAction; no additional route engine.
            // One request per turn, max three per GUID, retry after 30 seconds.
            for (auto const& m : op.Members)
            {
                auto* p = Find(m.Guid);
                if (p->GetMap()->IsDungeon() || p->IsInAreaTriggerRadius(trigger))
                    continue;
                if (now < entry.NextMove[m.Guid])
                    continue;
                if (entry.Moves[m.Guid] >= 3)
                    return fail("entry_approach_retry_budget_exhausted");
                ++entry.Moves[m.Guid];
                entry.NextMove[m.Guid] = now + 30;
                if (!SaveEntry(op, entry))
                    return fail("entry_group_ownership_changed");
                p->GetMotionMaster()->MovePoint(trigger->map, trigger->x, trigger->y, trigger->z,
                                                FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true, false);
                return wait("dungeon_entry_approach_requested");
            }
            return wait("dungeon_entry_waiting_approach");
        }

        // The tank/leader enters first. Observe the actual allocated normal
        // instance before admitting followers; never select/create an instance.
        Player* candidate = nullptr;
        if (!entry.Exit.Instance)
            candidate = Find(op.Leader);
        else
            for (auto const& m : op.Members)
                if (!Find(m.Guid)->GetMap()->IsDungeon())
                {
                    candidate = Find(m.Guid);
                    break;
                }
        if (!candidate || candidate->GetMap()->IsDungeon() || !candidate->IsInAreaTriggerRadius(trigger))
            return fail("entry_portal_candidate_changed");
        auto guid = candidate->GetGUID().GetCounter();
        if (now < entry.NextRequest[guid])
            return wait("dungeon_entry_waiting_request_ack");
        if (entry.Requests[guid] >= 3)
            return fail("entry_portal_retry_budget_exhausted");
        ++entry.Requests[guid];
        entry.NextRequest[guid] = now + 5;
        if (!SaveEntry(op, entry))
            return fail("entry_group_ownership_changed");
        // The ordinary session handler repeats geometry, script, map/access
        // and lockout checks and drives the normal transfer. No GM flags or
        // direct TeleportTo into an instance. Issuance is not arrival evidence.
        WorldPacket packet(CMSG_AREATRIGGER, 4);
        packet << entry.Trigger;
        packet.rpos(0);
        candidate->GetSession()->HandleAreaTriggerOpcode(packet);
        return wait("dungeon_entry_portal_requested");
    }

    std::optional<std::string> PrepareEntryCleanup(Operation const& op) override
    {
        auto entry = EntryReceipt(op);
        if (!entry)
            return std::nullopt;
        if (op.State != OperationState::Closing || !EntryIdentity(op))
            return "entry_cleanup_owned_group_or_member_changed";
        unsigned inside = 0;
        if (auto reason = ObserveEntry(op, *entry, inside); !reason.empty())
            return reason;
        if (!SaveEntry(op, *entry))
            return "entry_group_ownership_changed";
        if (entry->Exit.Instance)
            return PrepareDungeonExit(op, entry->Exit.Map, entry->Exit.Instance);
        // Nobody entered; ObserveEntry has proven everyone outside and unbound.
        // Ordinary group cleanup still checks alive/combat/teleport/SQL absence.
        return std::string{};
    }

    bool RecoveryCandidate(Operation const& op, uint32 guid) const override
    {
        if (!guid || !op.GroupConfirmed || op.State != OperationState::Closing ||
            op.Execution != ExecutionMode::RealGroup || op.Members.size() != 5 ||
            !Runtime().Cache().Ready() || Find(guid))
            return false;
        auto* group = sGroupMgr->GetGroupByGUID(op.Group);
        if (!group)
            return false;
        auto evidence = Inspect(op.Group);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto tracked = _tracked.find(op.Group);
            if (tracked == _tracked.end() || !tracked->second)
                return false;
        }
        // Offline members cannot satisfy the gameplay SafeControl bit.
        // Prove the same locally created group, then validate every member.
        evidence.SafeControl = true;
        if (!RealGroupExecutor::Owned(op, evidence))
            return false;
        bool found = false;
        for (auto const& member : op.Members)
        {
            auto record = Runtime().Cache().Get(member.Guid);
            auto object = ObjectGuid::Create<HighGuid::Player>(member.Guid);
            auto const* entry = sCharacterCache->GetCharacterCacheByGuid(object);
            if (!entry || entry->AccountId != member.Account || entry->GuildId != op.Guild ||
                entry->GroupGuid.GetCounter() != op.Group || member.Guild != op.Guild ||
                sCharacterCache->GetCharacterTeamByGuid(object) != op.Faction ||
                !record.IdentityValid || !record.AccountIsRandomBot || record.State != EnrollmentState::Persistent ||
                record.Account != member.Account || record.Guild != member.Guild ||
                Runtime().Cache().OperationOwner(member.Guid) != op.Id ||
                sWorldSessionMgr->FindSession(member.Account) || !sRandomPlayerbotMgr.IsDedicatedRandomAccount(member.Account))
                return false;
            if (auto* p = Find(member.Guid))
                if (!Controlled(p) || p->GetGroup() != group || p->GetOriginalGroup() ||
                    p->GetGroupInvite() || p->InBattleground() || p->InArena() ||
                    p->InBattlegroundQueue() || sLFGMgr->GetState(p->GetGUID()) != lfg::LFG_STATE_NONE ||
                    p->GetSession()->GetAccountId() != member.Account || p->GetTeamId() != op.Faction)
                    return false;
            found = found || member.Guid == guid;
        }
        return found;
    }
    std::string PrepareDungeonExit(Operation const& op, uint32 map, uint32 instance) override
    {
        if (!op.GroupConfirmed || op.State != OperationState::Closing || !map || !instance ||
            op.Execution != ExecutionMode::RealGroup || op.Members.size() != 5)
            return "exit_intent_not_confirmed";
        auto* group = sGroupMgr->GetGroupByGUID(op.Group);
        if (!group)
            return "exit_owned_group_missing";
        auto evidence = Inspect(op.Group);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto tracked = _tracked.find(op.Group);
            if (tracked == _tracked.end() || !tracked->second)
                return "exit_group_ownership_changed";
        }
        // Identity checks below deliberately allow combat, death, and pending
        // teleport acknowledgements; Inspect.SafeControl is for gameplay and
        // disband, not for proving that this is still our group.
        evidence.SafeControl = true;
        if (!RealGroupExecutor::Owned(op, evidence))
            return "exit_group_ownership_changed";
        ExitEvidence exit{op.Id, map, instance};
        Player* inside = nullptr;
        bool awaitingNaturalRecovery = false, retryExhausted = false;
        std::map<uint32, unsigned> attempts;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto prior = _exitAttempts.find(op.Group);
            if (prior != _exitAttempts.end())
                attempts = prior->second;
        }
        // Validate every participant before requesting even one teleport.
        for (auto const& member : op.Members)
        {
            auto* p = Find(member.Guid);
            if (!Controlled(p) || p->GetGroup() != group || p->GetOriginalGroup() ||
                p->GetGroupInvite() || p->GetSession()->GetAccountId() != member.Account ||
                p->GetGuildId() != op.Guild || member.Guild != op.Guild || p->GetTeamId() != op.Faction ||
                Runtime().Cache().OperationOwner(member.Guid) != op.Id ||
                p->InBattleground() || p->InArena() || p->InBattlegroundQueue() ||
                sLFGMgr->GetState(p->GetGUID()) != lfg::LFG_STATE_NONE ||
                p->GetDungeonDifficulty() != DUNGEON_DIFFICULTY_NORMAL)
                return "exit_member_missing_or_control_changed";
            // Do not touch permanent, extended, heroic or unrelated binds.
            if (!OnlyRunBinds(p, exit))
                return "exit_foreign_or_permanent_binding";
            if (p->IsBeingTeleported() || !p->IsInWorld() || !p->GetMap())
                return "exit_waiting_teleport_ack_or_world";
            if (p->IsInFlight())
                return "exit_member_in_flight";
            if (p->GetMap()->IsDungeon())
            {
                if (p->GetMapId() != map || p->GetInstanceId() != instance ||
                    p->GetMap()->GetDifficulty() != DUNGEON_DIFFICULTY_NORMAL)
                    return "exit_member_wrong_instance";
                if (!p->IsAlive())
                    awaitingNaturalRecovery = true;
                else if (attempts[member.Guid] >= 3)
                    retryExhausted = true;
                else if (!inside)
                    inside = p;
            }
            else if (!p->IsAlive() || p->IsInCombat())
                awaitingNaturalRecovery = true;
        }
        if (inside)
        {
            // The loaded core portal's destination, not a guessed coordinate
            // or homebind. Reject a nested instance/BG/arena destination.
            auto const* portal = sObjectMgr->GetGoBackTrigger(map);
            auto const* destination = portal ? sMapStore.LookupEntry(portal->target_mapId) : nullptr;
            if (!destination || destination->Instanceable() || portal->target_mapId == map)
                return "exit_no_valid_outdoor_portal";
            {
                std::lock_guard<std::mutex> lock(_mutex);
                auto tracked = _tracked.find(op.Group);
                if (tracked == _tracked.end() || !tracked->second)
                    return "exit_group_ownership_changed";
                ++_exitAttempts[op.Group][inside->GetGUID().GetCounter()];
            }
            // At most one request per scheduler turn, three per member.
            // TeleportTo performs
            // normal map access, script, combat and session transfer handling.
            // Its boolean is NOT an arrival acknowledgement.
            return inside->TeleportTo(portal->target_mapId, portal->target_X, portal->target_Y,
                                      portal->target_Z, portal->target_Orientation)
                       ? "exit_teleport_requested" : "exit_teleport_rejected";
        }
        if (retryExhausted)
            return "exit_retry_budget_exhausted_manual_recovery";
        if (awaitingNaturalRecovery)
            return "exit_waiting_natural_death_or_combat_recovery";
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto tracked = _tracked.find(op.Group);
            if (tracked == _tracked.end() || !tracked->second)
                return "exit_group_ownership_changed";
            _exits[op.Group] = exit;
        }
        return "";
    }
    bool Disband(uint32 id) override
    {
        auto e = Inspect(id);
        if (!e.Id || !e.Normal || !e.SafeControl || !e.SafeToDisband)
            return false;
        sGroupMgr->GetGroupByGUID(id)->Disband();
        return !sGroupMgr->GetGroupByGUID(id);
    }
    bool ParticipantsUngrouped(Operation const& op) const override
    {
        for (auto const& m : op.Members)
        {
            auto* c = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(m.Guid));
            if (!c || c->AccountId != m.Account || !c->GroupGuid.IsEmpty())
                return false;
            auto* p = Find(m.Guid);
            if (op.GroupConfirmed && !p)
                return false;
            if (p && (p->GetGroup() || p->GetOriginalGroup() ||
                      (op.Group && (p->IsBeingTeleported() || !p->IsInWorld() || !p->GetMap() ||
                                    p->GetMap()->IsDungeon()))))
                return false;
        }
        return true;
    }

private:
    std::optional<EntryEvidence> EntryReceipt(Operation const& op) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto tracked = _tracked.find(op.Group);
        auto entry = _entries.find(op.Group);
        if (tracked == _tracked.end() || !tracked->second || entry == _entries.end() ||
            entry->second.Exit.Operation != op.Id)
            return std::nullopt;
        return entry->second;
    }
    bool SaveEntry(Operation const& op, EntryEvidence const& entry)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto tracked = _tracked.find(op.Group);
        if (tracked == _tracked.end() || !tracked->second)
            return false;
        _entries[op.Group] = entry;
        return true;
    }
    // Unlike gameplay colocation, ownership allows a transfer or death to be
    // observed for cleanup, but never an unleased, missing or human member.
    bool EntryIdentity(Operation const& op) const
    {
        if (!op.GroupConfirmed || op.Execution != ExecutionMode::RealGroup ||
            op.Members.size() != 5 || !Runtime().Cache().Ready())
            return false;
        auto* group = sGroupMgr->GetGroupByGUID(op.Group);
        if (!group)
            return false;
        auto evidence = Inspect(op.Group);
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto tracked = _tracked.find(op.Group);
            if (tracked == _tracked.end() || !tracked->second)
                return false;
        }
        evidence.SafeControl = true;
        if (!RealGroupExecutor::Owned(op, evidence))
            return false;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!Controlled(p) || p->GetGroup() != group || p->GetOriginalGroup() ||
                p->GetGroupInvite() || p->GetSession()->GetAccountId() != m.Account ||
                p->GetGuildId() != op.Guild || m.Guild != op.Guild || p->GetTeamId() != op.Faction ||
                Runtime().Cache().OperationOwner(m.Guid) != op.Id ||
                p->InBattleground() || p->InArena() || p->InBattlegroundQueue() ||
                sLFGMgr->GetState(p->GetGUID()) != lfg::LFG_STATE_NONE ||
                p->GetDungeonDifficulty() != DUNGEON_DIFFICULTY_NORMAL)
                return false;
        }
        return true;
    }
    std::string ObserveEntry(Operation const& op, EntryEvidence& entry, unsigned& inside) const
    {
        inside = 0;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!p || p->IsBeingTeleported() || !p->IsInWorld() || !p->GetMap())
                return "entry_waiting_transfer_or_world_ack";
            if (!p->GetMap()->IsDungeon())
                continue;
            // Actual normal entry observed for a GUID whose portal request was
            // issued here; unrelated instance arrival cannot establish proof.
            if (!entry.Requests.count(m.Guid) || p->GetMapId() != entry.Exit.Map ||
                !p->GetInstanceId() || p->GetMap()->GetDifficulty() != DUNGEON_DIFFICULTY_NORMAL ||
                (entry.Exit.Instance && entry.Exit.Instance != p->GetInstanceId()))
                return "entry_wrong_or_unreceipted_instance";
            if (!entry.Exit.Instance)
            {
                if (m.Guid != op.Leader)
                    return "entry_leader_instance_not_confirmed";
                entry.Exit.Instance = p->GetInstanceId();
            }
            ++inside;
        }
        for (auto const& m : op.Members)
            if (!OnlyRunBinds(Find(m.Guid), entry.Exit))
                return "entry_foreign_or_unreceipted_binding";
        return {};
    }
    uint32 _pilot = 0, _realmExpansion = 0;
    mutable std::mutex _mutex;
    std::map<uint32, bool> _tracked;
    std::map<uint32, ExitEvidence> _exits;
    std::map<uint32, EntryEvidence> _entries;
    std::map<uint32, std::map<uint32, unsigned>> _exitAttempts;
    std::atomic<std::size_t> _trackedCount{0};
    uint32 _addingGroup = 0, _addingMember = 0;
} port;
class OwnershipObserver final : public GroupScript
{
public:
    OwnershipObserver()
        : GroupScript("AutonomyGroupOwnership", {GROUPHOOK_ON_ADD_MEMBER, GROUPHOOK_ON_REMOVE_MEMBER,
                                                 GROUPHOOK_ON_CHANGE_LEADER, GROUPHOOK_ON_DISBAND})
    {
    }
    void OnAddMember(Group* g, ObjectGuid member) override
    {
        port.Changed(g->GetGUID().GetCounter(), member.GetCounter());
    }
    void OnRemoveMember(Group* g, ObjectGuid, RemoveMethod, ObjectGuid, char const*) override
    {
        port.Changed(g->GetGUID().GetCounter());
    }
    void OnChangeLeader(Group* g, ObjectGuid, ObjectGuid) override { port.Changed(g->GetGUID().GetCounter()); }
    void OnDisband(Group* g) override { port.Gone(g->GetGUID().GetCounter()); }
};
} // namespace
GroupPort& CoreGroups() { return port; }
void RegisterCoreGroupObserver() { new OwnershipObserver(); }
} // namespace PlayerbotAutonomy
#else
// A missing core capability is an unavailable adapter, never simulated success.
namespace PlayerbotAutonomy
{
namespace
{
class MissingGroupPort final : public GroupPort
{
public:
    bool Available() const override { return false; }
    std::string Admission(Operation const&) const override { return "core_group_adapter_unavailable"; }
    GroupEvidence Inspect(std::uint32_t) const override { return {}; }
    std::uint32_t Create(std::uint32_t) override { return 0; }
    bool Add(Operation const&, RosterMember const&) override { return false; }
    bool Disband(std::uint32_t) override { return false; }
    bool ParticipantsUngrouped(Operation const&) const override { return false; }
} port;
} // namespace
GroupPort& CoreGroups() { return port; }
void RegisterCoreGroupObserver() {}
} // namespace PlayerbotAutonomy
#endif
