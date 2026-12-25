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
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Persistence/EnrollmentRuntime.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "RandomPlayerbotMgr.h"
#include "TC9Sidecar.h"
#include "WorldSessionMgr.h"
#include <atomic>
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
    uint32 _pilot = 0, _realmExpansion = 0;
    mutable std::mutex _mutex;
    std::map<uint32, bool> _tracked;
    std::map<uint32, ExitEvidence> _exits;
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
