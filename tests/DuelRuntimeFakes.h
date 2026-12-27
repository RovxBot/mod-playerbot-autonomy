#ifndef AUTONOMY_DUEL_RUNTIME_FAKES_H
#define AUTONOMY_DUEL_RUNTIME_FAKES_H
#include <cstdint>
#include <map>
#include <vector>

enum class HighGuid { Player };
struct ObjectGuid
{
    uint32_t Low = 0;
    template<HighGuid> static ObjectGuid Create(uint32_t guid) { return {guid}; }
    uint32_t GetCounter() const { return Low; }
    explicit operator bool() const { return Low != 0; }
    bool operator==(ObjectGuid const& o) const { return Low == o.Low; }
};
struct WorldSession { uint32_t Account = 0; uint32_t GetAccountId() const { return Account; } };
struct Player
{
    uint32_t Guid, GuildId = 5, Faction = 0, Level = 55;
    WorldSession Session;
    float X = -9110, Y = 400, Z = 92;
    bool Trusted = true, Alive = true, World = true, Grouped = false;
    ObjectGuid Flag;
    uint64_t Lease = 0;
    bool Arrived = false, Recovered = true;
    explicit Player(uint32_t guid) : Guid(guid), Session{guid + 100} {}
    bool IsInWorld() const { return World; }
    bool IsAlive() const { return Alive; }
    bool IsBeingTeleported() const { return false; }
    uint32_t GetGuildId() const { return GuildId; }
    uint32_t GetTeamId() const { return Faction; }
    bool GetGroup() const { return Grouped; }
    bool GetOriginalGroup() const { return false; }
    uint32_t GetMapId() const { return 0; }
    uint32_t GetZoneId() const { return 12; }
    float GetPositionX() const { return X; }
    float GetPositionY() const { return Y; }
    float GetPositionZ() const { return Z; }
    ObjectGuid GetGUID() const { return {Guid}; }
    WorldSession* GetSession() { return &Session; }
    uint32_t GetLevel() const { return Level; }
};
namespace ObjectAccessor
{
inline std::map<uint32_t, Player*> Players;
inline Player* FindConnectedPlayer(ObjectGuid guid)
{
    auto it = Players.find(guid.Low);
    return it == Players.end() ? nullptr : it->second;
}
}
struct Guild
{
    std::map<uint32_t, int> Members;
    bool GetMember(ObjectGuid guid) const { return Members.count(guid.Low) != 0; }
    uint32_t GetMemberCount() const { return Members.size(); }
    auto const& GetUnorderedMembers() const { return Members; }
};
struct GuildMgr
{
    Guild Actual, Other;
    Guild* GetGuildById(uint32_t id) { return id == 5 ? &Actual : id == 6 ? &Other : nullptr; }
};
inline GuildMgr guildMgr;
inline auto* sGuildMgr = &guildMgr;
namespace PlayerbotAutonomy
{
enum class GuildPhase { Managed, Quarantined };
enum class EnrollmentState { Persistent, Other };
struct GuildIntent { uint32_t Guild = 5, Faction = 0; GuildPhase Phase = GuildPhase::Managed; };
struct GuildApi
{
    bool Available = true, Safe = true;
    std::map<uint32_t, GuildIntent> Data{{1, {}}};
    auto const& Intents() const { return Data; }
    bool Ready() const { return Available; }
    struct View { bool Safe; };
    View Inspect(GuildIntent const&) const { return {Safe}; }
};
inline GuildApi& Guilds() { static GuildApi g; return g; }
struct EnrollmentRecord
{
    bool IdentityValid = true, AccountIsRandomBot = true;
    EnrollmentState State = EnrollmentState::Persistent;
    uint32_t Account = 0, Guild = 5;
};
struct EnrollmentCache
{
    std::map<uint32_t, uint64_t> Leases;
    bool Ready() const { return true; }
    EnrollmentRecord Get(uint32_t guid) const { return {true, true, EnrollmentState::Persistent, guid + 100, ObjectAccessor::Players.at(guid)->GuildId}; }
    uint64_t OperationOwner(uint32_t guid) const
    {
        auto it = Leases.find(guid);
        return it == Leases.end() ? 0 : it->second;
    }
    uint32_t Reserved() const { return 0; }
    bool AcquireOperation(uint64_t id, std::vector<uint32_t> const& ids)
    {
        for (auto guid : ids)
            if (OperationOwner(guid))
                return false;
        for (auto guid : ids)
            Leases[guid] = id;
        return true;
    }
    void ReleaseOperation(uint64_t id)
    {
        for (auto it = Leases.begin(); it != Leases.end();)
            if (it->second == id)
                it = Leases.erase(it);
            else
                ++it;
    }
};
struct EnrollmentRuntime
{
    bool Enabled = true;
    EnrollmentCache Data;
    bool ActivityReady() const { return true; }
    bool ActivityEnabled() const { return Enabled; }
    EnrollmentCache& Cache() { return Data; }
};
inline EnrollmentRuntime& Runtime() { static EnrollmentRuntime r; return r; }
struct OperationRuntime
{
    bool Recovered = true;
    bool RecoveryComplete() const { return Recovered; }
};
inline OperationRuntime& Operations() { static OperationRuntime o; return o; }
}
namespace Playerbots::BotDuel
{
inline constexpr unsigned ContractVersion = 1, PracticeContractVersion = 1;
struct PracticePoint { uint32_t Map = 0, Zone = 0; float X = 0, Y = 0, Z = 0; };
inline bool ResolvePracticePoint(Player*, uint32_t map, uint32_t zone, float x, float y, PracticePoint& point)
{
    point = {map, zone, x, y, 92};
    return true;
}
inline bool CanAttend(Player* p) { return p && p->Trusted && p->Alive && !p->Grouped && !p->Flag; }
inline bool SetPracticeGoal(Player* p, uint64_t lease, PracticePoint const&, bool)
{
    if (!CanAttend(p) || (p->Lease && p->Lease != lease))
        return false;
    p->Lease = lease;
    p->Arrived = false;
    return true;
}
inline void ClearPracticeGoal(Player* p, uint64_t lease) { if (p && p->Lease == lease) p->Lease = 0; }
inline bool PracticeArrived(Player* p, uint64_t lease) { return p && p->Lease == lease && p->Arrived; }
inline bool PracticeRecovered(Player* p) { return p && p->Recovered; }
inline uint32_t ChallengeCalls = 0, InterruptCalls = 0;
inline bool Controlled(Player* p) { return p && p->Trusted; }
inline bool CanChallenge(Player* p) { return Controlled(p) && !p->Flag; }
inline bool Challenge(Player* first, Player* second)
{
    ++ChallengeCalls;
    first->Flag = second->Flag = {ChallengeCalls};
    return true;
}
inline ObjectGuid FindFlag(Player* first, Player* second)
{
    return first && second && first->Flag == second->Flag ? first->Flag : ObjectGuid{};
}
inline bool Interrupt(Player* first, Player* second, ObjectGuid flag)
{
    if (!Controlled(first) || !Controlled(second) || !(FindFlag(first, second) == flag))
        return false;
    ++InterruptCalls;
    first->Flag = second->Flag = {};
    return true;
}
}
template<class... T> void FakeLog(T&&...) {}
#define LOG_INFO(...) FakeLog(__VA_ARGS__)
#define LOG_ERROR(...) FakeLog(__VA_ARGS__)
#endif
