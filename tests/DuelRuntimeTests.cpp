// Exercise the real world scheduler with deterministic engine boundary fakes.
#include "DuelRuntimeFakes.h"
#include "../src/Social/DuelRuntime.cpp"
#include <cassert>

int main()
{
    using namespace PlayerbotAutonomy;
    namespace Native = Playerbots::BotDuel;
    Player a(1), b(2);
    ObjectAccessor::Players = {{1, &a}, {2, &b}};
    sGuildMgr->Actual.Members = {{1, 1}, {2, 1}};
    DuelSettings s;
    ConfigureDuels(s);
    UpdateDuels(10000);
    assert(Active.empty() && Runtime().Cache().Leases.empty());
    s.Enabled = true;
    ConfigureDuels(s);
    Operations().Recovered = false;
    UpdateDuels(10000);
    assert(Active.empty());
    Operations().Recovered = true;
    assert(Runtime().Cache().AcquireOperation(7, {1}));
    UpdateDuels(10000);
    assert(Active.empty() && Native::ChallengeCalls == 0);
    Runtime().Cache().ReleaseOperation(7);
    Guilds().Safe = false;
    UpdateDuels(10000);
    assert(Active.empty());
    Guilds().Safe = true;
    UpdateDuels(10000);
    assert(Active.size() == 1 && Native::ChallengeCalls == 1);
    assert(Runtime().Cache().OperationOwner(1) & SocialLeaseNamespace);
    Active.begin()->second.Deadline = 0;
    UpdateDuels(1000);
    assert(Active.empty() && Runtime().Cache().Leases.empty() && Native::InterruptCalls == 1);
    UpdateDuels(10000);
    assert(Active.empty() && Native::ChallengeCalls == 1); // cooldown
    GuildCooldown.clear();
    UpdateDuels(10000);
    assert(Active.size() == 1);
    b.Trusted = false;
    UpdateDuels(1000);
    assert(Active.empty() && Runtime().Cache().Leases.empty() && Native::InterruptCalls == 1);
    b.Trusted = true;
    a.Flag = b.Flag = {};
    GuildCooldown.clear();
    UpdateDuels(10000);
    assert(Active.size() == 1);
    a.Flag = b.Flag = {}; // Native core completed the duel.
    UpdateDuels(1000);
    assert(Active.empty() && Runtime().Cache().Leases.empty());
    GuildCooldown.clear();
    UpdateDuels(10000);
    assert(Active.size() == 1);
    s.Enabled = false;
    ConfigureDuels(s);
    UpdateDuels(1000);
    assert(Active.empty() && Runtime().Cache().Leases.empty() && Native::InterruptCalls == 2);
    StopDuels();
}
