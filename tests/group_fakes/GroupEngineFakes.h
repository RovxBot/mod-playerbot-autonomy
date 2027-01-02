#ifndef AUTONOMY_GROUP_ENGINE_FAKES_H
#define AUTONOMY_GROUP_ENGINE_FAKES_H
#include <cstdint>
#include <cmath>
#include <set>
#include <cassert>
#include <array>
#include <map>
#include <vector>
using uint8 = std::uint8_t;
using uint32 = std::uint32_t;
using uint64 = std::uint64_t;
enum class HighGuid
{
    Player,
    Group
};
struct ObjectGuid
{
    uint32 Id = 0;
    template <HighGuid> static ObjectGuid Create(uint32 id) { return {id}; }
    uint32 GetCounter() const { return Id; }
    bool IsEmpty() const { return !Id; }
};
enum Difficulty
{
    DUNGEON_DIFFICULTY_NORMAL,
    DUNGEON_DIFFICULTY_HEROIC,
    MAX_DIFFICULTY
};
inline constexpr Difficulty RAID_DIFFICULTY_10MAN_NORMAL = DUNGEON_DIFFICULTY_NORMAL;
class Group;
enum GroupHook
{
    GROUPHOOK_ON_ADD_MEMBER,
    GROUPHOOK_ON_REMOVE_MEMBER,
    GROUPHOOK_ON_CHANGE_LEADER,
    GROUPHOOK_ON_DISBAND
};
enum RemoveMethod : uint8
{
    GROUP_REMOVEMETHOD_DEFAULT
};
class GroupScript;
inline GroupScript* Observer = nullptr;
class GroupScript
{
public:
    GroupScript(char const*, std::vector<GroupHook>) { Observer = this; }
    virtual ~GroupScript() = default;
    virtual void OnAddMember(Group*, ObjectGuid) {}
    virtual void OnRemoveMember(Group*, ObjectGuid, RemoveMethod, ObjectGuid, char const*) {}
    virtual void OnChangeLeader(Group*, ObjectGuid, ObjectGuid) {}
    virtual void OnDisband(Group*) {}
};
struct Player;
inline constexpr uint32 CMSG_AREATRIGGER = 990;
struct WorldPacket
{
    uint32 Trigger = 0;
    WorldPacket(uint32 opcode, uint32) { assert(opcode == CMSG_AREATRIGGER); }
    WorldPacket& operator<<(uint32 id) { Trigger = id; return *this; }
    void rpos(uint32 pos) { assert(!pos); }
};
struct AreaTrigger
{
    uint32 entry = 2230, map = 1;
    float x = 0, y = 0, z = 0;
};
inline constexpr int FORCED_MOVEMENT_NONE = 0;
inline unsigned MoveCalls = 0, EntryCalls = 0;
inline uint32 LastEntryGuid = 0;
enum MovementSlot { MOTION_SLOT_ACTIVE };
enum MovementGeneratorType { IDLE_MOTION_TYPE, FOLLOW_MOTION_TYPE, POINT_MOTION_TYPE };
struct MovementGenerator {};
template<class T> struct FollowMovementGenerator : MovementGenerator
{
    T* Target = nullptr;
    T* GetTarget() const { return Target; }
};
template<class T> struct PointMovementGenerator : MovementGenerator
{
    float X = 0, Y = 0, Z = 0;
    bool GetDestination(float& x, float& y, float& z) const { x = X; y = Y; z = Z; return true; }
};
inline unsigned FollowCalls = 0, StopCalls = 0;
struct MotionMaster
{
    MovementGeneratorType Type = IDLE_MOTION_TYPE;
    FollowMovementGenerator<Player> Follow;
    PointMovementGenerator<Player> Point;
    bool Moving = false;
    void MovePoint(uint32, float x, float y, float z, int, float, float, bool generatePath, bool forceDestination)
    {
        assert(generatePath && !forceDestination);
        ++MoveCalls;
        Type = POINT_MOTION_TYPE;
        Point.X = x; Point.Y = y; Point.Z = z;
        Moving = true;
    }
    void MoveFollow(Player* target, float, float)
    {
        ++FollowCalls;
        Type = FOLLOW_MOTION_TYPE;
        Follow.Target = target;
        Moving = true;
    }
    MovementGeneratorType GetMotionSlotType(int) const { return Type; }
    MovementGenerator* GetMotionSlot(int)
    {
        return Type == FOLLOW_MOTION_TYPE ? static_cast<MovementGenerator*>(&Follow) : static_cast<MovementGenerator*>(&Point);
    }
    void MovementExpiredOnSlot(MovementSlot) { ++StopCalls; Type = IDLE_MOTION_TYPE; Moving = false; }
};
struct FactionTemplateEntry
{
    uint32 faction = 0;
    bool Friendly = false, Hostile = false, Neutral = false;
    bool IsHostileTo(FactionTemplateEntry const&) const { return Hostile; }
    bool IsFriendlyTo(FactionTemplateEntry const&) const { return Friendly; }
    bool IsNeutralToAll() const { return Neutral; }
};
struct FactionEntry { bool CanHaveReputation() const { return true; } };
template<class T> struct FakeStore
{
    std::map<uint32, T> Data;
    T const* LookupEntry(uint32 id) const { auto it = Data.find(id); return it == Data.end() ? nullptr : &it->second; }
};
inline FakeStore<FactionTemplateEntry> sFactionTemplateStore;
inline FakeStore<FactionEntry> sFactionStore;
inline constexpr int REP_NEUTRAL = 4;
struct ReputationMgr
{
    bool War = false;
    bool IsAtWar(FactionEntry const*) const { return War; }
};
struct WorldSession
{
    uint32 Account = 7;
    Player* Owner = nullptr;
    uint32 GetAccountId() const { return Account; }
    void HandleAreaTriggerOpcode(WorldPacket&);
};
struct PlayerbotAI
{
    bool HumanMaster = false;
    uint32 Gear = 180;
    bool HasGameClientMaster() const { return HumanMaster; }
    uint32 GetEquipGearScore(Player*) const { return Gear; }
};
struct Map
{
    enum EnterState
    {
        CAN_ENTER,
        DENIED
    };
    bool Dungeon = false;
    Difficulty DifficultyId = DUNGEON_DIFFICULTY_NORMAL;
    Difficulty GetDifficulty() const { return DifficultyId; }
    bool IsDungeon() const { return Dungeon; }
};
inline unsigned TeleportCalls = 0;
struct Player
{
    struct Item
    {
        bool Present = true, Broken = false;
        bool IsBroken() const { return Broken; }
    };
    std::array<Item, 19> Equipment;
    Item* GetItemByPos(uint8, uint8 slot) { return Equipment.at(slot).Present ? &Equipment.at(slot) : nullptr; }
    uint32 Id = 0, Guild = 23, Team = 0, Level = 80, MapId = 0, InstanceId = 0;
    bool Human = false, Self = false, Gm = false, HasAI = true, World = true, Alive = true;
    bool AcceptTeleport = true, Online = true;
    bool AtPortal = true, AcceptEntry = true, Transport = false, Vehicle = false;
    float PortalDistance = 10.f;
    bool UseCoordinates = false;
    float X = 0, Y = 0, Z = 0, TeleportX = 0, TeleportY = 0, TeleportZ = 0;
    uint32 TeleportMap = 0, Phase = 1, Faction = 99;
    int Reputation = REP_NEUTRAL;
    ReputationMgr Rep;
    bool InSamePhase(uint32 phase) const { return Phase & phase; }
    FactionTemplateEntry const* GetFactionTemplateEntry() const { return sFactionTemplateStore.LookupEntry(Faction); }
    ReputationMgr& GetReputationMgr() { return Rep; }
    int GetReputationRank(uint32) const { return Reputation; }
    MotionMaster Motion;
    bool Combat = false, Teleport = false, Flight = false, Bg = false, Arena = false, Queue = false, Bound = false;
    uint32 BoundMap = 389, BoundInstance = 88;
    Difficulty BoundDifficulty = DUNGEON_DIFFICULTY_NORMAL;
    bool PermanentBind = false, ExtendedBind = false;
    Difficulty DungeonDifficulty = DUNGEON_DIFFICULTY_NORMAL, RaidDifficulty = RAID_DIFFICULTY_10MAN_NORMAL;
    Group* Party = nullptr;
    Group* Original = nullptr;
    Group* Invite = nullptr;
    WorldSession Session;
    PlayerbotAI AI;
    Map Location;
    ObjectGuid GetGUID() const { return {Id}; }
    WorldSession* GetSession() { Session.Owner = this; return &Session; }
    MotionMaster* GetMotionMaster() { return &Motion; }
    bool GetTransport() const { return Transport; }
    bool GetVehicle() const { return Vehicle; }
    float GetDistance(float x, float y, float z) const
    {
        return UseCoordinates ? std::sqrt((X-x)*(X-x)+(Y-y)*(Y-y)+(Z-z)*(Z-z)) : PortalDistance;
    }
    float GetDistance(Player const* p) const { return GetDistance(p->X, p->Y, p->Z); }
    bool IsStopped() const { return !Motion.Moving; }
    void StopMoving() { Motion.Moving = false; }
    bool IsInAreaTriggerRadius(AreaTrigger const* trigger) const { return AtPortal && MapId == trigger->map; }
    uint32 GetGuildId() const { return Guild; }
    bool IsGameMaster() const { return Gm; }
    bool IsInWorld() const { return World; }
    bool IsAlive() const { return Alive; }
    bool IsInCombat() const { return Combat; }
    bool IsBeingTeleported() const { return Teleport; }
    bool IsInFlight() const { return Flight; }
    Map* GetMap() { return &Location; }
    Group* GetGroup() const { return Party; }
    Group* GetOriginalGroup() const { return Original; }
    Group* GetGroupInvite() const { return Invite; }
    bool InBattleground() const { return Bg; }
    bool InArena() const { return Arena; }
    bool InBattlegroundQueue() const { return Queue; }
    uint32 GetMapId() const { return MapId; }
    uint32 GetInstanceId() const { return InstanceId; }
    uint32 GetLevel() const { return Level; }
    uint32 GetTeamId() const { return Team; }
    Difficulty GetDungeonDifficulty() const { return DungeonDifficulty; }
    Difficulty GetRaidDifficulty() const { return RaidDifficulty; }
    bool TeleportTo(uint32 map, float x, float y, float z, float)
    {
        ++TeleportCalls;
        if (!AcceptTeleport || (map != 1 && map != 0 && map != 530))
            return false;
        TeleportMap = map; TeleportX = x; TeleportY = y; TeleportZ = z;
        Teleport = true; // Test must acknowledge actual arrival separately.
        return true;
    }
};
inline void WorldSession::HandleAreaTriggerOpcode(WorldPacket& packet)
{
    assert(Owner && Owner->AtPortal && packet.Trigger == 2230 && !Owner->Teleport);
    ++EntryCalls;
    LastEntryGuid = Owner->Id;
    if (Owner->AcceptEntry)
        Owner->Teleport = true; // Actual map/instance arrival is separate test evidence.
}
inline constexpr uint8 INVENTORY_SLOT_BAG_0 = 255, EQUIPMENT_SLOT_MAINHAND = 15;
inline constexpr uint8 EQUIPMENT_SLOT_START = 0, EQUIPMENT_SLOT_END = 19;
inline std::map<uint32, Player> Players;
#define GET_PLAYERBOT_AI(p) ((p) && (p)->HasAI ? &(p)->AI : nullptr)
inline bool IsRealPlayer(Player* p) { return p->Human; }
inline bool IsSelfBot(Player* p) { return p->Self; }
namespace ObjectAccessor
{
inline Player* FindConnectedPlayer(ObjectGuid id)
{
    auto it = Players.find(id.Id);
    return it == Players.end() || !it->second.Online ? nullptr : &it->second;
}
} // namespace ObjectAccessor
struct CacheEntry
{
    uint32 AccountId = 7, GuildId = 23, Team = 0;
    ObjectGuid GroupGuid;
};
struct CharacterCache
{
    std::map<uint32, CacheEntry> Entries;
    uint32 GetCharacterTeamByGuid(ObjectGuid id) const { return Entries.at(id.Id).Team; }
    CacheEntry* GetCharacterCacheByGuid(ObjectGuid id)
    {
        auto it = Entries.find(id.Id);
        return it == Entries.end() ? nullptr : &it->second;
    }
};
inline CharacterCache Cache;
#define sCharacterCache (&Cache)
struct GroupMgr
{
    std::map<uint32, Group*> Groups;
    Group* GetGroupByGUID(uint32 id)
    {
        auto it = Groups.find(id);
        return it == Groups.end() ? nullptr : it->second;
    }
    void AddGroup(Group* g);
};
inline GroupMgr Groups;
#define sGroupMgr (&Groups)
inline unsigned CreateCalls = 0, AddCalls = 0, DisbandCalls = 0;
class Group
{
public:
    struct Slot
    {
        ObjectGuid guid;
    };
    uint32 Id = 0, Leader = 0;
    bool Raid = false, Lfg = false, Bg = false;
    std::vector<Slot> Slots;
    bool Create(Player* p)
    {
        ++CreateCalls;
        Id = 991;
        Leader = p->Id;
        return AddMember(p);
    }
    bool AddMember(Player* p)
    {
        ++AddCalls;
        Slots.push_back({{p->Id}});
        p->Party = this;
        Cache.Entries[p->Id].GroupGuid = {Id};
        if (Observer)
            Observer->OnAddMember(this, p->GetGUID());
        return true;
    }
    ObjectGuid GetGUID() const { return {Id}; }
    ObjectGuid GetLeaderGUID() const { return {Leader}; }
    std::vector<Slot> const& GetMemberSlots() const { return Slots; }
    uint32 GetMembersCount() const { return Slots.size(); }
    bool isRaidGroup() const { return Raid; }
    bool isLFGGroup() const { return Lfg; }
    bool isBGGroup() const { return Bg; }
    Difficulty GetDungeonDifficulty() const { return DUNGEON_DIFFICULTY_NORMAL; }
    void Disband()
    {
        ++DisbandCalls;
        if (Observer)
            Observer->OnDisband(this);
        for (auto s : Slots)
        {
            auto& p = Players.at(s.guid.Id);
            // Model ordinary GROUP_LEAVE for normal nonpermanent binds.
            if (!p.PermanentBind && !p.Location.Dungeon)
                p.Bound = false;
            p.Party = nullptr;
            Cache.Entries[s.guid.Id].GroupGuid = {};
        }
        Groups.Groups.erase(Id);
        delete this;
    }
};
inline void GroupMgr::AddGroup(Group* g) { Groups[g->Id] = g; }
struct InstanceSave
{
    uint32 Map = 389, Instance = 88;
    Difficulty DifficultyId = DUNGEON_DIFFICULTY_NORMAL;
    uint32 GetMapId() const { return Map; }
    uint32 GetInstanceId() const { return Instance; }
    Difficulty GetDifficulty() const { return DifficultyId; }
};
struct InstancePlayerBind
{
    InstanceSave* save;
    bool perm, extended;
};
struct InstanceSaveMgr
{
    InstanceSave Save;
    std::map<uint32, InstancePlayerBind> PlayerGetBoundInstances(ObjectGuid id, Difficulty difficulty)
    {
        auto const& p = Players.at(id.Id);
        if (!p.Bound || difficulty != p.BoundDifficulty)
            return {};
        Save = {p.BoundMap, p.BoundInstance, p.BoundDifficulty};
        return {{p.BoundMap, {&Save, p.PermanentBind, p.ExtendedBind}}};
    }
};
inline InstanceSaveMgr Saves;
#define sInstanceSaveMgr (&Saves)
namespace lfg
{
inline constexpr unsigned LFG_STATE_NONE = 0;
}
struct LfgMgr
{
    unsigned GetState(ObjectGuid id) { return Players.at(id.Id).Queue ? 1 : 0; }
};
inline LfgMgr Lfg;
#define sLFGMgr (&Lfg)
struct SessionMgr
{
    bool Human = false;
    WorldSession S;
    WorldSession* FindSession(uint32) { return Human ? &S : nullptr; }
};
inline SessionMgr Sessions;
#define sWorldSessionMgr (&Sessions)
struct RandomMgr
{
    bool Dedicated = true;
    bool IsDedicatedRandomAccount(uint32) const { return Dedicated; }
    Player* GetPlayerBot(ObjectGuid id) { return ObjectAccessor::FindConnectedPlayer(id); }
};
inline RandomMgr Random;
#define sRandomPlayerbotMgr Random
struct Sidecar
{
    bool Cluster = false;
    bool ClusterModeEnabled() const { return Cluster; }
};
inline Sidecar Cloud;
#define sToCloud9Sidecar (&Cloud)
struct MapMgr
{
    static bool IsValidMapCoord(uint32, float x, float y, float z, float o) { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(o); }
    bool Allowed = true;
    uint32 LastMap = 0;
    Map::EnterState PlayerCannotEnter(uint32 map, Player*, bool)
    {
        LastMap = map;
        return Allowed && (map == 389 || map == 543 || map == 1 || map == 0 || map == 530) ? Map::CAN_ENTER : Map::DENIED;
    }
};
struct AreaTriggerTeleport
{
    uint32 target_mapId = 1;
    float target_X = 1, target_Y = 2, target_Z = 3, target_Orientation = 0;
};
inline constexpr uint32 UNIT_NPC_FLAG_INNKEEPER = 128;
struct CreatureTemplate { uint32 faction = 0, npcflag = UNIT_NPC_FLAG_INNKEEPER; };
struct CreatureData
{
    uint32 spawnId = 0, mapid = 1, id = 1, poolId = 0, spawnGroupId = 0,
           spawnMask = 1, movementType = 0, npcflag = 0, phaseMask = 1;
#ifdef AUTONOMY_TEST_LEGACY_SPAWNS
    uint32 id2 = 0, id3 = 0;
#endif
    bool dbData = true;
    float posX = 0, posY = 0, posZ = 0, orientation = 0;
};
namespace Acore
{
struct GridCoord { uint32 GetId() const { return 0; } };
inline GridCoord ComputeGridCoord(float, float) { return {}; }
}
struct FakeObjectMgr
{
    std::map<uint32, CreatureData> Creatures;
    std::map<uint32, CreatureTemplate> Templates;
#ifndef AUTONOMY_TEST_LEGACY_SPAWNS
    std::set<uint32> RollingSpawns;
    bool RollsSpawnEntry(CreatureData const*, uint32 spawn) const { return RollingSpawns.count(spawn) != 0; }
#endif
    struct Grid { std::set<uint32> creatures; } Active;
    auto const& GetAllCreatureData() const { return Creatures; }
    CreatureData const* GetCreatureData(uint32 spawn) const
    {
        auto it = Creatures.find(spawn); return it == Creatures.end() ? nullptr : &it->second;
    }
    CreatureTemplate const* GetCreatureTemplate(uint32 id) const
    {
        auto it = Templates.find(id); return it == Templates.end() ? nullptr : &it->second;
    }
    Grid const& GetGridObjectGuids(uint32, uint32, uint32) const { return Active; }
    bool PortalPresent = true;
    AreaTriggerTeleport Portal;
    AreaTrigger Trigger;
    std::map<uint32, AreaTriggerTeleport> Entrances{{2230, {389, 0, 0, 0, 0}}};
    std::map<uint32, AreaTriggerTeleport> const& GetAllAreaTriggerTeleports() const { return Entrances; }
    AreaTrigger const* GetAreaTrigger(uint32 id) const { return Entrances.count(id) ? &Trigger : nullptr; }
    AreaTriggerTeleport const* GetAreaTriggerTeleport(uint32 id) const
    {
        auto it = Entrances.find(id);
        return it == Entrances.end() ? nullptr : &it->second;
    }
    AreaTriggerTeleport const* GetGoBackTrigger(uint32 map) const { return PortalPresent && map == 389 ? &Portal : nullptr; }
};
inline FakeObjectMgr Objects;
#define sObjectMgr (&Objects)
struct MapEntry
{
    bool Instanced = false;
    uint32 ExpansionId = 0;
    bool Instanceable() const { return Instanced; }
    bool IsContinent() const { return !Instanced; }
    uint32 Expansion() const { return ExpansionId; }
};
struct FakeMapStore
{
    MapEntry Outdoor, Instance{true}, Outland{false, 1}, Northrend{false, 2};
    MapEntry const* LookupEntry(uint32 map) const { return map == 0 || map == 1 ? &Outdoor : map == 530 ? &Outland : map == 571 ? &Northrend : map == 389 ? &Instance : nullptr; }
};
inline FakeMapStore sMapStore;
inline MapMgr Maps;
#define sMapMgr (&Maps)
namespace PlayerbotAutonomy
{
enum class EnrollmentState
{
    Unknown,
    Persistent
};
struct Record
{
    bool IdentityValid = true, AccountIsRandomBot = true;
    EnrollmentState State = EnrollmentState::Persistent;
    uint32 Account = 7, Guild = 23;
};
struct EnrollmentCache
{
    Record Row;
    uint64 Owner = 42;
    bool IsReady = true;
    bool Ready() const { return IsReady; }
    Record Get(uint32) const { return Row; }
    uint64 OperationOwner(uint32) const { return Owner; }
};
struct FakeRuntime
{
    EnrollmentCache Records;
    EnrollmentCache& Cache() { return Records; }
};
inline FakeRuntime RuntimeInstance;
inline FakeRuntime& Runtime() { return RuntimeInstance; }
} // namespace PlayerbotAutonomy
#endif
