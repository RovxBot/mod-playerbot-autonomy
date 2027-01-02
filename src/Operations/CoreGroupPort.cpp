#include "RealGroupExecutor.h"
#include "DungeonBridge.h"

#if __has_include("Group.h") && __has_include("TC9Sidecar.h")
#include "CharacterCache.h"
#include "CreatureData.h"
#include "GridDefines.h"
#include "Log.h"
#include "ReputationMgr.h"
#include "TargetedMovementGenerator.h"
#include "PointMovementGenerator.h"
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
struct InnPoint
{
    uint32 Spawn = 0, Map = 0;
    float X = 0, Y = 0, Z = 0, Orientation = 0;
};
struct EntryEvidence
{
    ExitEvidence Exit;
    uint32 Trigger = 0, SourceMap = 0;
    std::map<uint32, unsigned> Moves, Requests;
    std::map<uint32, uint64> NextMove, NextRequest;
    InnPoint Inn;
    bool Staged = false;
    std::map<uint32, unsigned> StageRequests, FollowRequests;
    std::map<uint32, uint64> NextStage, NextFollow;
    std::set<uint32> FollowIssued;
    unsigned LeaderMoves = 0;
    uint64 NextLeader = 0;
};
constexpr float LocalEntranceRange = 150.0f;
constexpr float InnRange = 10.0f, FormationRange = 30.0f;
bool Outdoor(uint32 map, uint32 expansion)
{
    auto const* entry = sMapStore.LookupEntry(map);
    return entry && entry->IsContinent() && !entry->Instanceable() && entry->Expansion() <= expansion;
}
// Newer cores keep spawn-entry rolls in ObjectMgr; older ones expose
// alternate creature template IDs directly in CreatureData.
template<class Manager, class Data>
auto HasAlternateInnEntry(Manager const& manager, Data const& data, int)
    -> decltype(manager.RollsSpawnEntry(&data, data.spawnId))
{
    return manager.RollsSpawnEntry(&data, data.spawnId);
}

template<class Manager, class Data>
bool HasAlternateInnEntry(Manager const&, Data const& data, long)
{
    return data.id2 || data.id3;
}

bool FriendlyInn(Player* p, CreatureData const& data, CreatureTemplate const& creature)
{
    auto const* inn = sFactionTemplateStore.LookupEntry(creature.faction);
    auto const* player = p->GetFactionTemplateEntry();
    if (!inn || !player || !p->InSamePhase(data.phaseMask) ||
        inn->IsHostileTo(*player) || player->IsHostileTo(*inn))
        return false;
    auto const* faction = sFactionStore.LookupEntry(inn->faction);
    if (faction && faction->CanHaveReputation())
    {
        if (p->GetReputationMgr().IsAtWar(faction) || p->GetReputationRank(inn->faction) < REP_NEUTRAL)
            return false;
        return true;
    }
    return inn->IsFriendlyTo(*player) || player->IsFriendlyTo(*inn) || inn->IsNeutralToAll();
}
bool ExactFollow(Player* p, Player* leader)
{
    auto* motion = p->GetMotionMaster();
    return motion->GetMotionSlotType(MOTION_SLOT_ACTIVE) == FOLLOW_MOTION_TYPE &&
           static_cast<FollowMovementGenerator<Player>*>(motion->GetMotionSlot(MOTION_SLOT_ACTIVE))->GetTarget() == leader;
}
template<class Trigger>
bool ExactApproach(Player* p, Trigger const* trigger)
{
    if (!trigger || p->GetMapId() != trigger->map)
        return false;
    auto* motion = p->GetMotionMaster();
    float x, y, z;
    return motion->GetMotionSlotType(MOTION_SLOT_ACTIVE) == POINT_MOTION_TYPE &&
           static_cast<PointMovementGenerator<Player>*>(motion->GetMotionSlot(MOTION_SLOT_ACTIVE))->GetDestination(x, y, z) &&
           x == trigger->x && y == trigger->y && z == trigger->z;
}
void StopApproach(Player* p)
{
    p->GetMotionMaster()->MovementExpiredOnSlot(MOTION_SLOT_ACTIVE);
    p->StopMoving();
}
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
        if (_realmExpansion != realmExpansion)
        {
            _innIndexReady = false;
            _innSpawns.clear();
        }
        _pilot = id;
        _realmExpansion = realmExpansion;
    }
    void ConfigureInnRendezvous(bool enabled) override
    {
        _innRendezvous = enabled;
        _innIndexReady = false;
        _innSpawns.clear();
    }
    void ConfigureCatalog(bool enabled) override { _catalogMode = enabled; }
    DungeonChoice Route(Operation const& op) const
    {
        if (!op.Route.Empty())
            return op.Route;
        // Legacy adapter clients may still supply the explicit RFC pilot.
        // The scheduler never launches a migrated zero-route operation.
        return (!_catalogMode && _pilot == 1) ? LegacyDungeon(_realmExpansion) : DungeonChoice{};
    }
    std::string PilotAdmission(Player* p, DungeonChoice const& route) const
    {
#if AUTONOMY_DC_BRIDGE
        auto profile = ResolveDungeon(route);
        if (!profile || route.RealmExpansion != _realmExpansion || route.IsCatalog() != _catalogMode)
            return "unsupported_pilot_or_realm_progression";
        if (!DungeonEligible(*profile, p->GetLevel(), GET_PLAYERBOT_AI(p)->GetEquipGearScore(p)))
            return "pilot_level_or_equipment_ineligible";
        if (!DcAutonomy::PilotEquipmentReady(p, INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND,
                                             EQUIPMENT_SLOT_START, EQUIPMENT_SLOT_END))
            return "pilot_equipment_missing_or_broken";
        // Normal core admission, not a grant of keys, levels or attunements.
        if (sMapMgr->PlayerCannotEnter(route.Map, p, true) != Map::CAN_ENTER)
            return "pilot_ordinary_instance_access_denied";
        return "";
#else
        (void)p; (void)route;
        return "dungeon_profile_provider_unavailable";
#endif
    }
    bool CatalogCandidate(RosterMember const& member, DungeonChoice const& route) const override
    {
        auto* p = Find(member.Guid);
        return _catalogMode && route.IsCatalog() && Controlled(p) && p->GetGuildId() == member.Guild &&
               p->GetSession()->GetAccountId() == member.Account && p->GetTeamId() == member.Faction &&
               p->IsInWorld() && p->IsAlive() && !p->IsInCombat() && !p->IsBeingTeleported() &&
               !p->IsInFlight() && p->GetMap() && Outdoor(p->GetMapId(), _realmExpansion) &&
               !p->GetTransport() && !p->GetVehicle() && !p->GetGroup() && !p->GetOriginalGroup() &&
               !p->GetGroupInvite() && !p->InBattlegroundQueue() && !p->InBattleground() && !p->InArena() &&
               sLFGMgr->GetState(p->GetGUID()) == lfg::LFG_STATE_NONE && !Bound(p) &&
               p->GetDungeonDifficulty() == DUNGEON_DIFFICULTY_NORMAL &&
               p->GetRaidDifficulty() == RAID_DIFFICULTY_10MAN_NORMAL &&
               PilotAdmission(p, route).empty();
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
            auto rejection = PilotAdmission(p, Route(op));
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
        if (!PilotAdmission(p, Route(op)).empty())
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
                if (!entry->Requests.count(member.Guid) && (entry->Staged || !entry->StageRequests.count(member.Guid)))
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
        auto route = Route(op);
        if (!ResolveDungeon(route) || route.Map != map || route.RealmExpansion != _realmExpansion ||
            route.IsCatalog() != _catalogMode)
            return fail("entry_profile_or_progression_denied");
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
            // Prove all five are outside and unbound before selecting either
            // a shared outdoor inn or the legacy local entrance.
            for (auto const& m : op.Members)
            {
                auto* p = Find(m.Guid);
                if (!p->IsAlive() || !p->IsInWorld() || p->IsBeingTeleported() ||
                    p->IsInFlight() || !p->GetMap() || p->GetMap()->IsDungeon() ||
                    p->GetTransport() || p->GetVehicle() || p->IsInCombat() || Bound(p) ||
                    !Outdoor(p->GetMapId(), _realmExpansion))
                    return fail("entry_initial_member_not_outside_unbound");
            }
            if (_innRendezvous)
            {
                if (!SelectInn(op, map, entry))
                    return fail("entry_no_eligible_innkeeper");
            }
            else
            {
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
            }
            entry.Exit = {op.Id, map, 0};
            if (!SaveEntry(op, entry))
                return fail("entry_group_ownership_changed");
            if (entry.Inn.Spawn)
            {
                LOG_INFO("module", "autonomy_expedition_rendezvous operation={} guild={} group={} dungeon_map={} trigger={} inn_spawn={} outdoor_map={}",
                         op.Id, op.Guild, op.Group, map, entry.Trigger, entry.Inn.Spawn, entry.Inn.Map);
                return wait("dungeon_rendezvous_selected");
            }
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

        if (entry.Inn.Spawn && !entry.Staged)
            return StageAtInn(op, entry, now);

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
            if (p->GetMapId() != entry.SourceMap || !std::isfinite(distance) ||
                (!entry.Inn.Spawn && distance > LocalEntranceRange))
                return fail("entry_member_outside_local_approach");
            if (auto reason = PilotAdmission(p, Route(op)); !reason.empty())
                return fail(reason);
            allAtPortal = allAtPortal && p->IsInAreaTriggerRadius(trigger);
        }
        if (entry.Inn.Spawn && !inside)
        {
            auto* leader = Find(op.Leader);
            if (!leader->IsInAreaTriggerRadius(trigger))
                return TravelTogether(op, entry, trigger, now);
            // Release only our exact follow/approach motions before ordinary
            // final portal positioning and leader-first admission.
            if (!entry.FollowIssued.empty() || (entry.LeaderMoves && ExactApproach(leader, trigger)))
            {
                StopEntryMotion(op, entry, trigger);
                entry.FollowIssued.clear();
                if (!SaveEntry(op, entry))
                    return fail("entry_group_ownership_changed");
                return wait("dungeon_rendezvous_entrance_reached");
            }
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
        if (entry->Inn.Spawn)
            StopEntryMotion(op, *entry, sObjectMgr->GetAreaTrigger(entry->Trigger));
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
    // Only stable, loaded innkeeper spawns. Exclude wandering, pooled,
    // inactive-event and ambiguous alternate-template spawns.
    CreatureTemplate const* InnTemplate(CreatureData const& data, bool requireActive = true) const
    {
        if (!data.dbData || data.poolId || data.spawnGroupId || HasAlternateInnEntry(*sObjectMgr, data, 0) ||
            data.movementType || !(data.spawnMask & 1) || !Outdoor(data.mapid, _realmExpansion) ||
            !MapMgr::IsValidMapCoord(data.mapid, data.posX, data.posY, data.posZ, data.orientation))
            return nullptr;
        auto const* creature = sObjectMgr->GetCreatureTemplate(data.id);
        if (!creature || !((data.npcflag ? data.npcflag : creature->npcflag) & UNIT_NPC_FLAG_INNKEEPER))
            return nullptr;
        if (!requireActive)
            return creature;
        auto const& grid = sObjectMgr->GetGridObjectGuids(data.mapid, 0, Acore::ComputeGridCoord(data.posX, data.posY).GetId());
        return grid.creatures.count(data.spawnId) ? creature : nullptr;
    }
    bool InnAllowed(Operation const& op, CreatureData const& data, CreatureTemplate const& creature) const
    {
        for (auto const& m : op.Members)
            if (!FriendlyInn(Find(m.Guid), data, creature))
                return false;
        return true;
    }
    bool SelectInn(Operation const& op, uint32 map, EntryEvidence& entry)
    {
        if (!_innIndexReady)
        {
            for (auto const& item : sObjectMgr->GetAllCreatureData())
                if (InnTemplate(item.second, false))
                    _innSpawns.push_back(item.first);
            _innIndexReady = true;
        }
        double best = 0;
        for (auto const& portal : sObjectMgr->GetAllAreaTriggerTeleports())
        {
            if (!portal.first || portal.second.target_mapId != map)
                continue;
            auto const* trigger = sObjectMgr->GetAreaTrigger(portal.first);
            if (!trigger || !Outdoor(trigger->map, _realmExpansion) ||
                !MapMgr::IsValidMapCoord(trigger->map, trigger->x, trigger->y, trigger->z, 0))
                continue;
            for (auto spawn : _innSpawns)
            {
                auto const* data = sObjectMgr->GetCreatureData(spawn);
                if (!data || data->mapid != trigger->map)
                    continue;
                auto const* creature = InnTemplate(*data);
                if (!creature || !InnAllowed(op, *data, *creature))
                    continue;
                double dx = double(data->posX) - trigger->x, dy = double(data->posY) - trigger->y,
                       dz = double(data->posZ) - trigger->z;
                double distance = dx * dx + dy * dy + dz * dz;
                if (entry.Trigger && (distance > best ||
                    (distance == best && std::make_pair(portal.first, spawn) >= std::make_pair(entry.Trigger, entry.Inn.Spawn))))
                    continue;
                best = distance;
                entry.Trigger = portal.first;
                entry.SourceMap = trigger->map;
                entry.Inn = {spawn, data->mapid, data->posX, data->posY, data->posZ, data->orientation};
            }
        }
        return entry.Inn.Spawn != 0;
    }
    EntryResult StageAtInn(Operation const& op, EntryEvidence& entry, uint64 now)
    {
        auto const& inn = entry.Inn;
        auto const* data = sObjectMgr->GetCreatureData(inn.Spawn);
        auto const* creature = data ? InnTemplate(*data) : nullptr;
        if (!creature || data->mapid != inn.Map || data->posX != inn.X || data->posY != inn.Y ||
            data->posZ != inn.Z || data->orientation != inn.Orientation || !InnAllowed(op, *data, *creature))
            return {EntryState::Failed, "entry_rendezvous_inn_changed"};
        Player* candidate = nullptr;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!p->IsAlive() || p->IsInCombat() || p->IsInFlight() || p->GetTransport() || p->GetVehicle() ||
                Bound(p) || !Outdoor(p->GetMapId(), _realmExpansion))
                return {EntryState::Failed, "entry_rendezvous_member_not_safe"};
            if (auto reason = PilotAdmission(p, Route(op)); !reason.empty())
                return {EntryState::Failed, reason};
            if (sMapMgr->PlayerCannotEnter(inn.Map, p, true) != Map::CAN_ENTER)
                return {EntryState::Failed, "entry_rendezvous_outdoor_access_denied"};
            float distance = p->GetDistance(inn.X, inn.Y, inn.Z);
            if (!std::isfinite(distance))
                return {EntryState::Failed, "entry_rendezvous_invalid_distance"};
            if (p->GetMapId() != inn.Map || distance > InnRange)
            {
                if (!candidate && now >= entry.NextStage[m.Guid])
                    candidate = p;
            }
        }
        if (!candidate)
        {
            for (auto const& m : op.Members)
            {
                auto* p = Find(m.Guid);
                if (p->GetMapId() != inn.Map || p->GetDistance(inn.X, inn.Y, inn.Z) > InnRange)
                    return {EntryState::Waiting, "dungeon_rendezvous_waiting_arrival"};
            }
            entry.Staged = true;
            if (!SaveEntry(op, entry))
                return {EntryState::Failed, "entry_group_ownership_changed"};
            return {EntryState::Waiting, "dungeon_rendezvous_confirmed"};
        }
        auto guid = candidate->GetGUID().GetCounter();
        if (entry.StageRequests[guid] >= 3)
            return {EntryState::Failed, "entry_rendezvous_retry_budget_exhausted"};
        ++entry.StageRequests[guid];
        entry.NextStage[guid] = now + 5;
        if (!SaveEntry(op, entry))
            return {EntryState::Failed, "entry_group_ownership_changed"};
        // Outdoor only; no hearthstone/homebind mutation or instance transfer.
        return {EntryState::Waiting, candidate->TeleportTo(inn.Map, inn.X, inn.Y, inn.Z, inn.Orientation) ?
            "dungeon_rendezvous_teleport_requested" : "dungeon_rendezvous_teleport_rejected"};
    }
    template<class Trigger>
    EntryResult TravelTogether(Operation const& op, EntryEvidence& entry, Trigger const* trigger, uint64 now)
    {
        auto* leader = Find(op.Leader);
        bool ready = true;
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (p == leader)
                continue;
            float distance = p->GetDistance(leader);
            ready = ready && std::isfinite(distance) && distance <= FormationRange && ExactFollow(p, leader);
        }
        if (!ready && entry.LeaderMoves && ExactApproach(leader, trigger))
            StopApproach(leader);
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (p == leader || ExactFollow(p, leader))
                continue;
            if (now < entry.NextFollow[m.Guid])
                continue;
            if (entry.FollowRequests[m.Guid] >= 6)
                return {EntryState::Failed, "entry_formation_follow_retry_budget_exhausted"};
            ++entry.FollowRequests[m.Guid];
            entry.NextFollow[m.Guid] = now + 10;
            entry.FollowIssued.insert(m.Guid);
            if (!SaveEntry(op, entry))
                return {EntryState::Failed, "entry_group_ownership_changed"};
            p->GetMotionMaster()->MoveFollow(leader, 3.0f + float(m.Guid % 3), 3.14159f);
            return {EntryState::Waiting, "dungeon_formation_follow_requested"};
        }
        if (!ready)
            return {EntryState::Waiting, "dungeon_formation_waiting_party"};
        if (entry.LeaderMoves && ExactApproach(leader, trigger) && !leader->IsStopped())
            return {EntryState::Waiting, "dungeon_formation_travelling"};
        if (now < entry.NextLeader)
            return {EntryState::Waiting, "dungeon_formation_waiting_path"};
        if (entry.LeaderMoves >= 12)
            return {EntryState::Failed, "entry_formation_path_retry_budget_exhausted"};
        ++entry.LeaderMoves;
        entry.NextLeader = now + 10;
        if (!SaveEntry(op, entry))
            return {EntryState::Failed, "entry_group_ownership_changed"};
        leader->GetMotionMaster()->MovePoint(trigger->map, trigger->x, trigger->y, trigger->z,
                                             FORCED_MOVEMENT_NONE, 0.0f, 0.0f, true, false);
        return {EntryState::Waiting, "dungeon_formation_departure_requested"};
    }
    template<class Trigger>
    void StopEntryMotion(Operation const& op, EntryEvidence const& entry, Trigger const* trigger)
    {
        auto* leader = Find(op.Leader);
        for (auto const& m : op.Members)
        {
            auto* p = Find(m.Guid);
            if (!p->IsInWorld() || p->GetMap()->IsDungeon() || p->IsInCombat())
                continue;
            if ((entry.FollowIssued.count(m.Guid) && ExactFollow(p, leader)) ||
                (((p == leader && entry.LeaderMoves) || entry.Moves.count(m.Guid)) && ExactApproach(p, trigger)))
                StopApproach(p);
        }
    }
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
    bool _innRendezvous = true, _innIndexReady = false, _catalogMode = false;
    std::vector<uint32> _innSpawns;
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
