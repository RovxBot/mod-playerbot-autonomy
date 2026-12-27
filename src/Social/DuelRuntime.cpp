#include "DuelRuntime.h"

#include "Log.h"

#if __has_include("BotDuel.h") && __has_include("Guild.h")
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
static_assert(Native::ContractVersion == 1, "Unsupported bot duel capability");
constexpr uint64_t SocialLeaseNamespace = uint64_t{1} << 63;  // Dungeon IDs use the low 63 bits.
struct ActiveDuel
{
    uint64_t Lease = 0, RequestDeadline = 0, Deadline = 0;
    uint32_t Slot = 0, Guild = 0, First = 0, Second = 0;
    ObjectGuid Flag;
    bool Closing = false;
    uint64_t CleanupDeadline = 0;
    std::string Reason;
};

DuelSettings Settings;
std::map<uint64_t, ActiveDuel> Active;
std::map<uint32_t, uint64_t> GuildCooldown;
std::map<uint32_t, uint32_t> MemberCursor;
uint64_t NextLease = 0, NextReport = 0;
uint64_t Unready = 0, ScannedGuilds = 0, EligibleBots = 0, NoPair = 0, Requests = 0, LeaseConflicts = 0;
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
    if (!Native::Controlled(p) || !p->IsInWorld() || !p->IsAlive() || p->IsBeingTeleported() ||
        p->GetGuildId() != guild || p->GetTeamId() != faction || p->GetGroup() || p->GetOriginalGroup() ||
        !InDuelArea(Settings, faction, p->GetMapId(), p->GetZoneId(), p->GetPositionX(), p->GetPositionY()))
        return false;
    auto guid = p->GetGUID().GetCounter();
    auto entry = Runtime().Cache().Get(guid);
    auto* actual = sGuildMgr->GetGuildById(guild);
    return actual && actual->GetMember(p->GetGUID()) && entry.IdentityValid && entry.AccountIsRandomBot &&
           entry.State == EnrollmentState::Persistent && entry.Account == p->GetSession()->GetAccountId() &&
           entry.Guild == guild && Runtime().Cache().OperationOwner(guid) == lease &&
           Runtime().Cache().Reserved() != guid;
}
void Release(ActiveDuel const& duel, uint64_t now, char const* reason)
{
    Runtime().Cache().ReleaseOperation(duel.Lease);
    GuildCooldown[duel.Slot] = now + Settings.CooldownSeconds;
    LOG_INFO("module", "autonomy_duel guild={} first={} second={} lease={} outcome={}",
             duel.Guild, duel.First, duel.Second, duel.Lease, reason);
}

void Observe(uint64_t now)
{
    for (auto it = Active.begin(); it != Active.end();)
    {
        auto& duel = it->second;
        auto* first = Find(duel.First);
        auto* second = Find(duel.Second);
        ObjectGuid const actualFlag = Native::FindFlag(first, second);
        if (!duel.Flag && actualFlag)
            duel.Flag = actualFlag;
        bool const matching = duel.Flag && actualFlag == duel.Flag;
        auto recorded = Guilds().Intents().find(duel.Slot);
        // Unrelated asynchronous recruitment writes must not cancel a duel;
        // recheck its own authoritative identities and live guild proof.
        bool const safe = Settings.Enabled && Runtime().ActivityEnabled() && Runtime().Cache().Ready() &&
                          Operations().RecoveryComplete() && recorded != Guilds().Intents().end() &&
                          recorded->second.Phase == GuildPhase::Managed && recorded->second.Guild == duel.Guild &&
                          Guilds().Inspect(recorded->second).Safe &&
                          Identity(first, duel.Guild, recorded->second.Faction, duel.Lease) &&
                          Identity(second, duel.Guild, recorded->second.Faction, duel.Lease);

        if (!duel.Closing)
        {
            auto decision = EvaluateDuel(Settings.Enabled, safe, matching, bool(duel.Flag),
                                         now, duel.RequestDeadline, duel.Deadline);
            if (decision == DuelDecision::Wait)
            {
                ++it;
                continue;
            }
            if (decision == DuelDecision::NativeEnded || decision == DuelDecision::RequestTimeout)
            {
                Release(duel, now, decision == DuelDecision::NativeEnded ? "native_duel_ended" : "request_timeout");
                it = Active.erase(it);
                continue;
            }
            duel.Closing = true;
            duel.CleanupDeadline = now + 10;
            duel.Reason = now >= duel.Deadline ? "duration_timeout" : "disabled_or_identity_changed";
        }

        // No other duel can be cancelled. On a control change, release to the
        // native owner instead of interfering with a real player or selfbot.
        if (!matching)
        {
            // Until the request deadline an accepted instant cast may still
            // publish its flag. Keep the lease briefly to observe it.
            if (!duel.Flag && now < duel.RequestDeadline)
            {
                ++it;
                continue;
            }
            Release(duel, now, duel.Reason.c_str());
        }
        else if (!Native::Controlled(first) || !Native::Controlled(second))
            Release(duel, now, "control_changed_native_handoff");
        else if (Native::Interrupt(first, second, duel.Flag))
            Release(duel, now, duel.Reason.c_str());
        else if (now >= duel.CleanupDeadline)
            Release(duel, now, "native_cleanup_unconfirmed");
        else
        {
            ++it;
            continue;
        }
        it = Active.erase(it);
    }
}
void Plan(uint64_t now)
{
    if (!Ready())
    {
        ++Unready;
        return;
    }
    if (Active.size() >= Settings.MaxConcurrent)
        return;
    auto it = Guilds().Intents().upper_bound(SlotCursor);
    if (it == Guilds().Intents().end())
        it = Guilds().Intents().begin();
    if (it == Guilds().Intents().end())
        return;
    auto const& intent = it->second;
    SlotCursor = it->first;
    ++ScannedGuilds;
    if (intent.Phase != GuildPhase::Managed || GuildCooldown[SlotCursor] > now ||
        !Guilds().Inspect(intent).Safe ||
        std::any_of(Active.begin(), Active.end(), [&](auto const& a) { return a.second.Slot == SlotCursor; }))
        return;
    auto* guild = sGuildMgr->GetGuildById(intent.Guild);
    if (!guild || guild->GetMemberCount() > 128)
        return;
    std::vector<DuelCandidate> candidates;
    for (auto const& member : guild->GetUnorderedMembers())
    {
        auto* p = Find(member.first);
        if (!Identity(p, intent.Guild, intent.Faction, 0) || !Native::CanChallenge(p))
            continue;
        candidates.push_back({member.first, p->GetSession()->GetAccountId(), intent.Guild, intent.Faction, p->GetLevel(),
                              p->GetMapId(), p->GetZoneId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ()});
    }
    EligibleBots += candidates.size();
    auto pair = SelectDuelPair(Settings, std::move(candidates), MemberCursor[SlotCursor]);
    if (!pair)
    {
        ++NoPair;
        return;
    }
    MemberCursor[SlotCursor] = pair->first;
    auto* first = Find(pair->first);
    auto* second = Find(pair->second);
    uint64_t const lease = SocialLeaseNamespace | ++NextLease;
    if (!Runtime().Cache().AcquireOperation(lease, {pair->first, pair->second}))
    {
        ++LeaseConflicts;
        return;
    }

    ActiveDuel duel;
    duel.Lease = lease;
    duel.Slot = SlotCursor;
    duel.Guild = intent.Guild;
    duel.First = pair->first;
    duel.Second = pair->second;
    duel.RequestDeadline = now + 10;
    duel.Deadline = now + Settings.DuelSeconds;
    if (!Identity(first, intent.Guild, intent.Faction, lease) ||
        !Identity(second, intent.Guild, intent.Faction, lease) || !Native::Challenge(first, second))
    {
        Runtime().Cache().ReleaseOperation(lease);
        GuildCooldown[SlotCursor] = now + Settings.IntervalSeconds;
        LOG_INFO("module", "autonomy_duel guild={} first={} second={} outcome=request_rejected",
                 intent.Guild, duel.First, duel.Second);
        return;
    }
    duel.Flag = Native::FindFlag(first, second);
    Active.emplace(lease, duel);
    ++Requests;
    LOG_INFO("module", "autonomy_duel guild={} first={} second={} lease={} outcome=requested",
             intent.Guild, duel.First, duel.Second, lease);
}
}  // namespace

void ConfigureDuels(DuelSettings settings)
{
    if (!settings.Valid())
    {
        settings = DuelSettings{};
        LOG_ERROR("module", "autonomy_duel disabled: invalid settings");
    }
    Settings = settings;
    UntilPlan = 0;
}
void UpdateDuels(uint32_t diff)
{
    if (!Settings.Enabled && Active.empty())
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
        Plan(now);
    }
    else
        UntilPlan -= diff;
    if (Settings.Enabled && now >= NextReport)
    {
        NextReport = now + 60;
        LOG_INFO("module", "autonomy_duel_status active={} guild_scans={} eligible_observations={} no_pair={} "
                           "requests={} lease_conflicts={} unready_cycles={}",
                 Active.size(), ScannedGuilds, EligibleBots, NoPair, Requests, LeaseConflicts, Unready);
    }
}
void StopDuels()
{
    // Core logout/map unload already ends native duels. No group, instance,
    // strategy override, or durable game mutation survives a process restart.
    for (auto const& entry : Active)
        Runtime().Cache().ReleaseOperation(entry.first);
    Active.clear();
    GuildCooldown.clear();
    MemberCursor.clear();
}
}  // namespace PlayerbotAutonomy
#else
namespace PlayerbotAutonomy
{
void ConfigureDuels(DuelSettings settings)
{
    if (settings.Enabled)
        LOG_ERROR("module", "autonomy_duel disabled: native bot duel capability unavailable");
}
void UpdateDuels(uint32_t) {}
void StopDuels() {}
}  // namespace PlayerbotAutonomy
#endif
