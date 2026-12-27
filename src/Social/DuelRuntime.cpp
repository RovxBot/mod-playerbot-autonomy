#include "DuelRuntime.h"

#include "Log.h"

#if __has_include("BotDuelTravel.h") && __has_include("Guild.h")
#include "BotDuelTravel.h"
#include "BotDuel.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Guild/GuildRuntime.h"
#include "ObjectAccessor.h"
#include "Operations/OperationRuntime.h"
#include "Player.h"
#include "WorldSession.h"

#include <chrono>
#include <map>
#include <string>

namespace PlayerbotAutonomy
{
namespace
{
namespace Native = Playerbots::BotDuel;
static_assert(Native::ContractVersion == 1 && Native::PracticeContractVersion == 1, "Unsupported duel capability");
constexpr uint64_t SocialLeaseNamespace = uint64_t{1} << 63;
enum class AttendanceState { Travelling, Waiting, Paired, Returning, Resting };
struct Attendee
{
    DuelCandidate Candidate;
    uint32_t Slot = 0, WaitingSlot = 0;
    uint64_t Lease = 0, Deadline = 0;
    AttendanceState State = AttendanceState::Travelling;
    Native::PracticePoint WaitingPoint;
};
struct ActiveDuel
{
    uint32_t First = 0, Second = 0, Faction = 0, Ring = 0;
    uint64_t Deadline = 0, RequestDeadline = 0, CleanupDeadline = 0;
    ObjectGuid Flag;
    bool Requested = false, Returning = false;
};
DuelSettings Settings;
std::map<uint32_t, Attendee> Attendees;
std::map<uint32_t, ActiveDuel> Active;
std::map<uint32_t, uint64_t> MemberCooldown;
std::map<uint32_t, uint32_t> MemberCursor;
uint64_t NextLease = 0, NextReport = 0;
uint64_t Unready = 0, ScannedGuilds = 0, EligibleBots = 0, Admissions = 0, Requests = 0;
uint64_t InvalidPoints = 0, LeaseConflicts = 0, TravelTimeouts = 0, WaitTimeouts = 0;
uint32_t SlotCursor = 0, UntilPlan = 0, UntilObserve = 0;

uint64_t Now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
Player* Find(uint32_t guid) { return ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid)); }
bool Ready()
{
    return Settings.Enabled && Guilds().Ready() && Runtime().ActivityReady() && Operations().RecoveryComplete();
}
bool Identity(Player* p, uint32_t guild, uint32_t faction, uint64_t lease)
{
    if (!Native::Controlled(p) || !p->IsAlive() || p->GetGuildId() != guild ||
        p->GetTeamId() != faction || p->GetGroup() || p->GetOriginalGroup())
        return false;
    auto guid = p->GetGUID().GetCounter();
    auto entry = Runtime().Cache().Get(guid);
    auto* actual = sGuildMgr->GetGuildById(guild);
    return actual && actual->GetMember(p->GetGUID()) && entry.IdentityValid && entry.AccountIsRandomBot &&
           entry.State == EnrollmentState::Persistent && entry.Account == p->GetSession()->GetAccountId() &&
           entry.Guild == guild && Runtime().Cache().OperationOwner(guid) == lease &&
           Runtime().Cache().Reserved() != guid;
}
bool Safe(Attendee const& a, Player* p)
{
    auto intent = Guilds().Intents().find(a.Slot);
    return Settings.Enabled && Runtime().ActivityEnabled() && Runtime().Cache().Ready() &&
           Operations().RecoveryComplete() && intent != Guilds().Intents().end() &&
           intent->second.Phase == GuildPhase::Managed && intent->second.Guild == a.Candidate.Guild &&
           intent->second.Faction == a.Candidate.Faction && Guilds().Inspect(intent->second).Safe &&
           Identity(p, a.Candidate.Guild, a.Candidate.Faction, a.Lease);
}
bool Point(Player* p, uint32_t faction, bool ring, uint32_t slot, uint32_t side, Native::PracticePoint& point)
{
    auto xy = PracticeXY(Settings, faction, ring, slot, side);
    if (Native::ResolvePracticePoint(p, faction == 0 ? 0 : 1, faction == 0 ? 12 : 14,
                                     xy.first, xy.second, point))
        return true;
    ++InvalidPoints;
    return false;
}
void Release(uint32_t guid, uint64_t now, char const* reason)
{
    auto it = Attendees.find(guid);
    if (it == Attendees.end())
        return;
    auto const& a = it->second;
    Native::ClearPracticeGoal(Find(guid), a.Lease);
    Runtime().Cache().ReleaseOperation(a.Lease);
    MemberCooldown[guid] = now + Settings.CooldownSeconds;
    LOG_INFO("module", "autonomy_duel_attendance guild={} guid={} lease={} outcome={}",
             a.Candidate.Guild, guid, a.Lease, reason);
    Attendees.erase(it);
}
void Return(uint32_t guid, uint64_t now)
{
    auto it = Attendees.find(guid);
    if (it == Attendees.end())
        return;
    auto& a = it->second;
    auto* p = Find(guid);
    if (!Safe(a, p) || !Native::SetPracticeGoal(p, a.Lease, a.WaitingPoint, true))
    {
        Release(guid, now, "return_unavailable");
        return;
    }
    a.State = AttendanceState::Returning;
    a.Deadline = now + Settings.TravelSeconds;
}
void Observe(uint64_t now)
{
    // Pair owns the ring until both characters have returned to their
    // individually reserved holding spots, or bounded cleanup expires.
    for (auto it = Active.begin(); it != Active.end();)
    {
        auto& duel = it->second;
        auto a = Attendees.find(duel.First), b = Attendees.find(duel.Second);
        auto* first = Find(duel.First);
        auto* second = Find(duel.Second);
        if (duel.Returning)
        {
            bool const leftFirst = a == Attendees.end() || a->second.State != AttendanceState::Returning;
            bool const leftSecond = b == Attendees.end() || b->second.State != AttendanceState::Returning;
            if ((leftFirst && leftSecond) || now >= duel.Deadline)
                it = Active.erase(it);
            else
                ++it;
            continue;
        }
        bool const safe = a != Attendees.end() && b != Attendees.end() &&
                          Safe(a->second, first) && Safe(b->second, second);
        if (!duel.Requested && safe && now < duel.Deadline)
        {
            if (Native::PracticeArrived(first, a->second.Lease) && Native::PracticeArrived(second, b->second.Lease) &&
                Native::CanChallenge(first) && Native::CanChallenge(second))
            {
                Native::ClearPracticeGoal(first, a->second.Lease);
                Native::ClearPracticeGoal(second, b->second.Lease);
                duel.Requested = true;
                duel.RequestDeadline = now + 10;
                duel.Deadline = now + Settings.DuelSeconds;
                if (Native::Challenge(first, second))
                {
                    ++Requests;
                    LOG_INFO("module", "autonomy_duel first={} second={} faction={} ring={} outcome=requested",
                             duel.First, duel.Second, duel.Faction, duel.Ring);
                }
            }
            ++it;
            continue;
        }
        ObjectGuid const actual = duel.Requested ? Native::FindFlag(first, second) : ObjectGuid{};
        if (!duel.Flag && actual)
            duel.Flag = actual;
        bool const matching = duel.Flag && actual == duel.Flag;
        if (duel.Requested && safe && now < duel.Deadline &&
            (matching || (!duel.Flag && now < duel.RequestDeadline)))
        {
            ++it;
            continue;
        }
        if (matching && Native::Controlled(first) && Native::Controlled(second))
        {
            if (!duel.CleanupDeadline)
                duel.CleanupDeadline = now + 10;
            if (!Native::Interrupt(first, second, duel.Flag) && now < duel.CleanupDeadline)
            {
                ++it;
                continue;
            }
        }
        // An unobserved asynchronous native request gets its publication window
        // before releasing ownership, even during disable or a control change.
        if (duel.Requested && !duel.Flag && now < duel.RequestDeadline)
        {
            ++it;
            continue;
        }
        LOG_INFO("module", "autonomy_duel first={} second={} faction={} ring={} outcome={}",
                 duel.First, duel.Second, duel.Faction, duel.Ring,
                 !safe ? "disabled_or_identity_changed" : !duel.Requested ? "ring_travel_timeout" :
                 matching ? "duration_timeout" : duel.Flag ? "native_duel_ended" : "request_timeout");
        Return(duel.First, now);
        Return(duel.Second, now);
        duel.Returning = true;
        duel.Deadline = now + Settings.TravelSeconds;
        ++it;
    }
    for (auto it = Attendees.begin(); it != Attendees.end();)
    {
        auto& a = it->second;
        auto guid = it++->first;
        if (a.State == AttendanceState::Paired)
            continue; // Pair owns native cleanup and both leases.
        auto* p = Find(guid);
        if (!Safe(a, p))
        {
            Release(guid, now, "disabled_or_identity_changed");
            continue;
        }
        if ((a.State == AttendanceState::Travelling || a.State == AttendanceState::Returning) &&
            Native::PracticeArrived(p, a.Lease))
        {
            bool const returning = a.State == AttendanceState::Returning;
            a.State = returning ? AttendanceState::Resting : AttendanceState::Waiting;
            a.Deadline = now + (returning ? Settings.RestSeconds : Settings.WaitSeconds);
            LOG_INFO("module", "autonomy_duel_attendance guid={} outcome={}", guid,
                     returning ? "resting" : "arrived_waiting");
        }
        if (a.State == AttendanceState::Resting && Native::PracticeRecovered(p))
            Release(guid, now, "recovered");
        else if (now >= a.Deadline)
        {
            TravelTimeouts += a.State == AttendanceState::Travelling || a.State == AttendanceState::Returning;
            WaitTimeouts += a.State == AttendanceState::Waiting;
            Release(guid, now, a.State == AttendanceState::Waiting ? "wait_timeout" :
                              a.State == AttendanceState::Resting ? "rest_timeout" : "travel_timeout");
        }
    }
}
void Match(uint64_t now)
{
    if (Active.size() >= Settings.MaxConcurrent)
        return;
    for (auto& first : Attendees)
    {
        auto& a = first.second;
        if (a.State != AttendanceState::Waiting)
            continue;
        auto* p = Find(first.first);
        if (!Safe(a, p) || !Native::PracticeArrived(p, a.Lease) || !Native::PracticeRecovered(p))
            continue;
        for (auto& second : Attendees)
        {
            auto& b = second.second;
            if (b.State != AttendanceState::Waiting || !PracticeMatch(Settings, a.Candidate, b.Candidate))
                continue;
            auto* q = Find(second.first);
            if (!Safe(b, q) || !Native::PracticeArrived(q, b.Lease) || !Native::PracticeRecovered(q))
                continue;
            for (uint32_t ring = 0; ring < Settings.SpotsPerFaction; ++ring)
            {
                if (std::any_of(Active.begin(), Active.end(), [&](auto const& pair)
                    { return pair.second.Faction == a.Candidate.Faction && pair.second.Ring == ring; }))
                    continue;
                Native::PracticePoint x, y;
                if (!Point(p, a.Candidate.Faction, true, ring, 0, x) ||
                    !Point(q, b.Candidate.Faction, true, ring, 1, y))
                    continue;
                if (!Native::SetPracticeGoal(p, a.Lease, x, false))
                    continue;
                if (!Native::SetPracticeGoal(q, b.Lease, y, false))
                {
                    Native::SetPracticeGoal(p, a.Lease, a.WaitingPoint, true);
                    continue;
                }
                a.State = b.State = AttendanceState::Paired;
                ActiveDuel duel;
                duel.First = first.first;
                duel.Second = second.first;
                duel.Faction = a.Candidate.Faction;
                duel.Ring = ring;
                duel.Deadline = now + 120;
                Active.emplace(duel.First, duel);
                LOG_INFO("module", "autonomy_duel first={} second={} faction={} ring={} outcome=ring_reserved",
                         duel.First, duel.Second, duel.Faction, ring);
                return;
            }
            // At most one candidate pair's four terrain probes per interval.
            return;
        }
    }
}
void Admit(uint64_t now)
{
    auto it = Guilds().Intents().upper_bound(SlotCursor);
    if (it == Guilds().Intents().end())
        it = Guilds().Intents().begin();
    if (it == Guilds().Intents().end())
        return;
    auto const& intent = it->second;
    SlotCursor = it->first;
    ++ScannedGuilds;
    if (intent.Phase != GuildPhase::Managed || intent.Faction > 1 || !Guilds().Inspect(intent).Safe)
        return;
    auto* guild = sGuildMgr->GetGuildById(intent.Guild);
    if (!guild || guild->GetMemberCount() > 128)
        return;
    // Leave capacity for expeditions and avoid concentrating the practice
    // population in a single guild.
    if (std::count_if(Attendees.begin(), Attendees.end(), [&](auto const& a)
        { return a.second.Candidate.Guild == intent.Guild; }) >= 2)
        return;
    std::vector<uint32_t> freeSlots;
    for (uint32_t slot = 0; slot < Settings.WaitingPerFaction; ++slot)
        if (std::none_of(Attendees.begin(), Attendees.end(), [&](auto const& a)
            { return a.second.Candidate.Faction == intent.Faction && a.second.WaitingSlot == slot; }))
            freeSlots.push_back(slot);
    if (freeSlots.empty())
        return;
    std::vector<uint32_t> candidates;
    for (auto const& member : guild->GetUnorderedMembers())
    {
        auto cooldown = MemberCooldown.find(member.first);
        if (cooldown != MemberCooldown.end() && cooldown->second > now)
            continue;
        auto* p = Find(member.first);
        if (!Identity(p, intent.Guild, intent.Faction, 0) || !Native::CanAttend(p) ||
            p->GetLevel() < Settings.MinLevel || p->GetLevel() > Settings.MaxLevel)
            continue;
        candidates.push_back(member.first);
    }
    EligibleBots += candidates.size();
    if (candidates.empty())
        return;
    std::sort(candidates.begin(), candidates.end());
    auto chosen = std::upper_bound(candidates.begin(), candidates.end(), MemberCursor[SlotCursor]);
    uint32_t const guid = chosen == candidates.end() ? candidates.front() : *chosen;
    MemberCursor[SlotCursor] = guid;
    auto* p = Find(guid);
    Native::PracticePoint point;
    auto validSlot = std::find_if(freeSlots.begin(), freeSlots.end(), [&](uint32_t slot)
        { return Point(p, intent.Faction, false, slot, 0, point); });
    if (validSlot == freeSlots.end())
        return;
    uint32_t const waitingSlot = *validSlot;
    uint64_t const lease = SocialLeaseNamespace | ++NextLease;
    if (!Runtime().Cache().AcquireOperation(lease, {guid}))
    {
        ++LeaseConflicts;
        return;
    }
    if (!Native::SetPracticeGoal(p, lease, point, true))
    {
        Runtime().Cache().ReleaseOperation(lease);
        return;
    }
    Attendee a;
    a.Candidate = {guid, p->GetSession()->GetAccountId(), intent.Guild, intent.Faction, p->GetLevel()};
    a.Slot = SlotCursor;
    a.WaitingSlot = waitingSlot;
    a.Lease = lease;
    a.Deadline = now + Settings.TravelSeconds;
    a.WaitingPoint = point;
    Attendees.emplace(guid, a);
    ++Admissions;
    LOG_INFO("module", "autonomy_duel_attendance guild={} guid={} faction={} waiting_slot={} outcome=travelling",
             intent.Guild, guid, intent.Faction, waitingSlot);
}
}  // namespace

void ConfigureDuels(DuelSettings settings)
{
    if (!settings.Valid())
    {
        settings = DuelSettings{};
        LOG_ERROR("module", "autonomy_duel disabled: invalid settings");
    }
    // A reload changing geometry or limits drains existing leased activities.
    if (!Attendees.empty() && (settings.Radius != Settings.Radius || settings.AllianceX != Settings.AllianceX ||
        settings.AllianceY != Settings.AllianceY || settings.HordeX != Settings.HordeX ||
        settings.HordeY != Settings.HordeY || settings.SpotsPerFaction != Settings.SpotsPerFaction ||
        settings.WaitingPerFaction != Settings.WaitingPerFaction || settings.MaxConcurrent != Settings.MaxConcurrent))
    {
        settings.Enabled = false;
        LOG_ERROR("module", "autonomy_duel disabled: reload changed active practice layout; re-enable after drain");
    }
    Settings = settings;
    UntilPlan = 0;
}
void UpdateDuels(uint32_t diff)
{
    if (!Settings.Enabled && Attendees.empty() && Active.empty())
        return;
    uint64_t const now = Now();
    if (diff >= UntilObserve)
    {
        UntilObserve = 1000;
        Observe(now);
    }
    else
        UntilObserve -= diff;
    if (diff >= UntilPlan)
    {
        UntilPlan = Settings.IntervalSeconds * 1000;
        for (auto it = MemberCooldown.begin(); it != MemberCooldown.end();)
            if (it->second <= now)
                it = MemberCooldown.erase(it);
            else
                ++it;
        if (Ready())
        {
            Match(now);
            Admit(now);
        }
        else
            ++Unready;
    }
    else
        UntilPlan -= diff;
    if (Settings.Enabled && now >= NextReport)
    {
        NextReport = now + 60;
        LOG_INFO("module", "autonomy_duel_status attendees={} active={} guild_scans={} eligible_observations={} "
                           "admissions={} requests={} invalid_points={} lease_conflicts={} travel_timeouts={} "
                           "wait_timeouts={} unready_cycles={}",
                 Attendees.size(), Active.size(), ScannedGuilds, EligibleBots, Admissions, Requests,
                 InvalidPoints, LeaseConflicts, TravelTimeouts, WaitTimeouts, Unready);
    }
}
void StopDuels()
{
    for (auto const& entry : Attendees)
    {
        Native::ClearPracticeGoal(Find(entry.first), entry.second.Lease);
        Runtime().Cache().ReleaseOperation(entry.second.Lease);
    }
    Active.clear();
    Attendees.clear();
    MemberCooldown.clear();
    MemberCursor.clear();
}
}  // namespace PlayerbotAutonomy
#else
namespace PlayerbotAutonomy
{
void ConfigureDuels(DuelSettings settings)
{
    if (settings.Enabled)
        LOG_ERROR("module", "autonomy_duel disabled: native practice travel capability unavailable");
}
void UpdateDuels(uint32_t) {}
void StopDuels() {}
}  // namespace PlayerbotAutonomy
#endif
