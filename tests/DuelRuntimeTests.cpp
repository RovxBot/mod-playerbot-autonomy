// Exercise the real world scheduler with deterministic engine boundary fakes.
#include "DuelRuntimeFakes.h"
#include "../src/Social/DuelRuntime.cpp"
#include <cassert>

int main()
{
    using namespace PlayerbotAutonomy;
    namespace Native = Playerbots::BotDuel;
    Player a(1), b(2), c(3), d(4);
    b.GuildId = d.GuildId = 6;
    ObjectAccessor::Players = {{1, &a}, {2, &b}, {3, &c}, {4, &d}};
    sGuildMgr->Actual.Members = {{1, 1}, {3, 1}};
    sGuildMgr->Other.Members = {{2, 1}, {4, 1}};
    Guilds().Data.emplace(2, GuildIntent{6, 0, GuildPhase::Managed});
    DuelSettings s;
    ConfigureDuels(s);
    UpdateDuels(10000);
    assert(Attendees.empty() && Runtime().Cache().Leases.empty());
    s.Enabled = true;
    ConfigureDuels(s);
    Operations().Recovered = false;
    UpdateDuels(10000);
    assert(Attendees.empty());
    Operations().Recovered = true;
    Guilds().Safe = false;
    UpdateDuels(10000);
    assert(Attendees.empty());
    Guilds().Safe = true;
    UpdateDuels(10000);
    UpdateDuels(10000);
    assert(Attendees.size() == 2 && Active.empty() && Native::ChallengeCalls == 0);
    assert(Attendees.at(1).WaitingSlot != Attendees.at(2).WaitingSlot);
    assert(Runtime().Cache().OperationOwner(1) & SocialLeaseNamespace);
    a.Arrived = b.Arrived = true;
    UpdateDuels(10000);
    assert(Active.size() == 1 && Native::ChallengeCalls == 0);
    a.Arrived = b.Arrived = true;
    UpdateDuels(1000);
    assert(Native::ChallengeCalls == 1);
    // Two more waiters can reserve a distinct ring while the first is active.
    UpdateDuels(10000);
    c.Arrived = d.Arrived = true;
    UpdateDuels(10000);
    assert(Active.size() == 2 && Active.at(1).Ring != Active.at(3).Ring);
    c.Arrived = d.Arrived = true;
    UpdateDuels(1000);
    assert(Native::ChallengeCalls == 2);
    Active.at(1).Deadline = 0;
    UpdateDuels(1000);
    assert(Native::InterruptCalls == 1 && Attendees.at(1).State == AttendanceState::Returning);
    a.Arrived = b.Arrived = true;
    a.Recovered = false;
    UpdateDuels(1000);
    assert(Attendees.at(1).State == AttendanceState::Resting && !Attendees.count(2));
    a.Recovered = true;
    UpdateDuels(1000);
    assert(!Attendees.count(1) && !Runtime().Cache().OperationOwner(1));
    d.Trusted = false;
    UpdateDuels(1000);
    assert(Native::InterruptCalls == 1); // never interrupt human handoff
    assert(!Attendees.count(4));
    s.Enabled = false;
    ConfigureDuels(s);
    UpdateDuels(1000);
    UpdateDuels(1000);
    assert(Attendees.empty() && Runtime().Cache().Leases.empty());
    StopDuels();
}
