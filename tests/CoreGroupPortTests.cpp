#include "GroupEngineFakes.h"
#include "Operations/RealGroupExecutor.h"
#include "Operations/DungeonBridge.h"
#include <cassert>
#include <iostream>
using namespace PlayerbotAutonomy;
Operation Setup()
{
    Players.clear();
    Cache.Entries.clear();
    Groups.Groups.clear();
    Operation op;
    op.Id = 42;
    op.Leader = 1;
    op.Guild = 23;
    op.Faction = 0;
    op.State = OperationState::Assembling;
    op.Execution = ExecutionMode::RealGroup;
    op.CreationFenced = true;
    for (uint32 n = 1; n <= 5; ++n)
    {
        Player p;
        p.Id = n;
        p.Level = 17;
        p.AI.Gear = 13;
        Players[n] = p;
        Cache.Entries[n] = {};
        RosterMember m;
        m.Guid = n;
        m.Account = 7;
        m.Guild = 23;
        m.Role = n == 1 ? CombatRole::Tank : n == 2 ? CombatRole::Healer : CombatRole::Dps;
        op.Members.push_back(m);
    }
    return op;
}
int main()
{
    RegisterCoreGroupObserver();
    auto& port = CoreGroups();
#if !AUTONOMY_DC_BRIDGE
    auto unavailable = Setup();
    assert(!port.Admission(unavailable).empty());
    assert(!RealGroupExecutor(port).Assemble(unavailable, true).Ready && CreateCalls == 0);
    std::cout << "PASS actual core adapter without compatible pilot headers: no group mutation\n";
    return 0;
#else
    assert(!port.Admission(Setup()).empty()); // Explicit profile opt-in is required.
    port.ConfigurePilot(1, 2);
    assert(!port.Admission(Setup()).empty()); // Never accepts a Wrath realm cap.
    port.ConfigurePilot(574, 1);
    assert(!port.Admission(Setup()).empty());
    port.ConfigurePilot(1, 1);
    // A cached/high equipped average cannot admit missing mandatory equipment
    // or any broken equipped item, for any of the five selected characters.
    for (uint32 guid = 1; guid <= 5; ++guid)
        for (uint8 fault = 0; fault <= EQUIPMENT_SLOT_END; ++fault)
        {
            auto invalid = Setup();
            auto& p = Players.at(guid);
            p.AI.Gear = 180;
            if (fault == EQUIPMENT_SLOT_END)
                p.Equipment[EQUIPMENT_SLOT_MAINHAND].Present = false;
            else
                p.Equipment[fault].Broken = true;
            auto creates = CreateCalls, adds = AddCalls;
            auto result = RealGroupExecutor(port).Assemble(invalid, true);
            assert(!result.Ready && !result.Group && result.Reason == "pilot_equipment_missing_or_broken");
            assert(CreateCalls == creates && AddCalls == adds);
        }
    for (unsigned fault = 0; fault < 19; ++fault)
    {
        auto op = Setup();
        auto& p = Players.at(3);
        auto& row = Runtime().Cache().Row;
        switch (fault)
        {
        case 0:
            p.Human = true;
            break;
        case 1:
            p.Self = true;
            break;
        case 2:
            p.AI.HumanMaster = true;
            break;
        case 3:
            p.Bound = true;
            break;
        case 4:
            p.Combat = true;
            break;
        case 5:
            p.Queue = true;
            break;
        case 6:
            p.Teleport = true;
            break;
        case 7:
            p.DungeonDifficulty = DUNGEON_DIFFICULTY_HEROIC;
            break;
        case 8:
            p.Team = 1;
            break;
        case 9:
            p.Level = 14;
            break;
        case 10:
            p.AI.Gear = 12;
            break;
        case 11:
            row.IdentityValid = false;
            break;
        case 12:
            row.State = EnrollmentState::Unknown;
            break;
        case 13:
            Sessions.Human = true;
            break;
        case 14:
            Random.Dedicated = false;
            break;
        case 15:
            Cloud.Cluster = true;
            break;
        case 16:
            Maps.Allowed = false;
            break;
        case 18:
            p.Level = 71;
            break;
        case 17:
            op.Members[1].Role = CombatRole::Dps;
            break;
        }
        auto calls = CreateCalls;
        assert(!RealGroupExecutor(port).Assemble(op, true).Ready && CreateCalls == calls);
        row = {};
        Sessions.Human = false;
        Random.Dedicated = true;
        Cloud.Cluster = false;
        Maps.Allowed = true;
    }
    auto op = Setup();
    auto result = RealGroupExecutor(port).Assemble(op, true);
    assert(result.Ready && CreateCalls == 1 && AddCalls == 5);
    assert(Maps.LastMap == 389);
    op.Group = result.Group;
    auto* actual = Groups.GetGroupByGUID(op.Group);
    assert(actual && actual->Leader == 1 && actual->Slots.size() == 5);
    Players.at(5).Human = true;
    assert(!RealGroupExecutor(port).Cleanup(op).Clean && !DisbandCalls);
    Players.at(5).Human = false;
    // Failed/partial portal entry and wrong instance identity never become
    // valid colocation or permission to disband an inside/bound character.
    for (auto& member : Players)
    {
        member.second.MapId = 389;
        member.second.InstanceId = 88;
        member.second.Location.Dungeon = true;
        member.second.Bound = true;
    }
    Players.at(5).MapId = 1; // Failed portal entry, separated from the other four.
    assert(port.Inspect(op.Group).Map == 0 && port.Inspect(op.Group).Instance == 0);
    assert(!RealGroupExecutor(port).Cleanup(op).Clean && !DisbandCalls);
    Players.at(5).MapId = 389;
    Players.at(5).InstanceId = 89;
    assert(port.Inspect(op.Group).Map == 0 && port.Inspect(op.Group).Instance == 0);
    assert(!RealGroupExecutor(port).Cleanup(op).Clean && !DisbandCalls);
    Players.at(5).InstanceId = 88;
    assert(port.Inspect(op.Group).Map == 389 && port.Inspect(op.Group).Instance == 88);
    for (auto& member : Players)
    {
        member.second.MapId = 1;
        member.second.InstanceId = 0;
        member.second.Location.Dungeon = false;
    }
    assert(!RealGroupExecutor(port).Cleanup(op).Clean && !DisbandCalls); // Exit leaves normal bindings.
    for (auto& member : Players)
        member.second.Bound = false; // Inject lawful reconciled absence, never force-unbind.
    Players.at(4).Location.Dungeon = true;
    assert(!RealGroupExecutor(port).Cleanup(op).Clean && !DisbandCalls);
    Players.at(4).Location.Dungeon = false;
    assert(RealGroupExecutor(port).Cleanup(op).Clean && DisbandCalls == 1);
    assert(RealGroupExecutor(port).Cleanup(op).Clean && DisbandCalls == 1);
    // Leadership changes remain a handoff even when someone changes it back
    // before the next scheduler observation.
    auto next = Setup();
    next.Group = RealGroupExecutor(port).Assemble(next, true).Group;
    actual = Groups.GetGroupByGUID(next.Group);
    Observer->OnChangeLeader(actual, {2}, {1});
    Observer->OnChangeLeader(actual, {1}, {2});
    assert(!RealGroupExecutor(port).Cleanup(next).Clean && DisbandCalls == 1);
    actual->Disband();
    assert(RealGroupExecutor(port).Cleanup(next).Clean);
    // Re-entrant group hooks can change gear after the initial admission.
    // The follower path must apply the same current equipment check again.
    for (bool missing : {false, true})
    {
        auto changed = Setup();
        assert(port.Admission(changed).empty());
        changed.Group = port.Create(changed.Leader);
        assert(changed.Group);
        auto& weapon = Players.at(2).Equipment[EQUIPMENT_SLOT_MAINHAND];
        if (missing)
            weapon.Present = false;
        else
            weapon.Broken = true;
        auto adds = AddCalls;
        assert(!port.Add(changed, changed.Members[1]) && AddCalls == adds);
        assert(RealGroupExecutor(port).Cleanup(changed).Clean);
    }
    // Closing a real run: no mutation before exact SQL confirmation or
    // when a member/instance/binding/exit is unsafe. Transfer acceptance is
    // not arrival; only ordinary group leave clears exact temporary binds.
    auto run = Setup();
    run.Group = RealGroupExecutor(port).Assemble(run, true).Group;
    assert(run.Group);
    for (auto& item : Players)
    {
        auto& p = item.second;
        p.MapId = 389; p.InstanceId = 88; p.Location.Dungeon = true; p.Bound = true;
        p.Combat = true;
    }
    run.State = OperationState::Closing;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_intent_not_confirmed");
    run.GroupConfirmed = true;
    // Recovery is allowed only for an offline member of this exact,
    // locally created, unchanged group with every identity and lease intact.
    auto& offline = Players.at(5);
    assert(!port.RecoveryCandidate(run, 5));
    offline.Online = false;
    assert(port.RecoveryCandidate(run, 5) && !port.RecoveryCandidate(run, 4));
    assert(!port.RecoveryCandidate(run, 6));
    run.GroupConfirmed = false;
    assert(!port.RecoveryCandidate(run, 5));
    run.GroupConfirmed = true;
    Runtime().Cache().Owner = 0;
    assert(!port.RecoveryCandidate(run, 5));
    Runtime().Cache().Owner = 42;
    Cache.Entries.at(5).GuildId = 99;
    assert(!port.RecoveryCandidate(run, 5));
    Cache.Entries.at(5).GuildId = 23;
    Cache.Entries.at(5).Team = 1;
    assert(!port.RecoveryCandidate(run, 5));
    Cache.Entries.at(5).Team = 0;
    Players.at(4).Self = true;
    assert(!port.RecoveryCandidate(run, 5));
    Players.at(4).Self = false;
    Runtime().Cache().IsReady = false;
    assert(!port.RecoveryCandidate(run, 5));
    Runtime().Cache().IsReady = true;
    assert(port.RecoveryCandidate(run, 5));
    offline.Online = true;
    auto calls = TeleportCalls;
    auto& last = Players.at(5);
    last.Human = true;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_member_missing_or_control_changed");
    last.Human = false;
    last.InstanceId = 99;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_member_wrong_instance");
    last.InstanceId = 88;
    last.PermanentBind = true;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_foreign_or_permanent_binding");
    last.PermanentBind = false;
    last.ExtendedBind = true;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_foreign_or_permanent_binding");
    last.ExtendedBind = false;
    last.BoundInstance = 99;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_foreign_or_permanent_binding");
    last.BoundInstance = 88;
    last.BoundDifficulty = DUNGEON_DIFFICULTY_HEROIC;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_foreign_or_permanent_binding");
    last.BoundDifficulty = DUNGEON_DIFFICULTY_NORMAL;
    Objects.PortalPresent = false;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_no_valid_outdoor_portal");
    Objects.PortalPresent = true;
    Objects.Portal.target_mapId = 389;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_no_valid_outdoor_portal");
    Objects.Portal.target_mapId = 1;
    assert(TeleportCalls == calls);
    Players.at(1).AcceptTeleport = false;
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_teleport_rejected");
    Players.at(1).AcceptTeleport = true;
    ++calls;
    auto disbands = DisbandCalls;
    // Dead member remains dead: no custom resurrection or corpse teleport.
    last.Alive = false;
    for (uint32 guid = 1; guid <= 4; ++guid)
    {
        assert(port.PrepareDungeonExit(run, 389, 88) == "exit_teleport_requested");
        assert(TeleportCalls == ++calls && Players.at(guid).Teleport);
        assert(port.PrepareDungeonExit(run, 389, 88) == "exit_waiting_teleport_ack_or_world");
        assert(TeleportCalls == calls && !RealGroupExecutor(port).Cleanup(run).Clean && DisbandCalls == disbands);
        auto& p = Players.at(guid);
        p.Teleport = p.Location.Dungeon = p.Combat = false;
        p.MapId = 1; p.InstanceId = 0;
    }
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_waiting_natural_death_or_combat_recovery");
    assert(!last.Alive && TeleportCalls == calls && !RealGroupExecutor(port).Cleanup(run).Clean);
    last.Alive = true; // Ordinary death recovery is simulated by the fixture.
    assert(port.PrepareDungeonExit(run, 389, 88) == "exit_teleport_requested");
    last.Teleport = last.Location.Dungeon = last.Combat = false;
    last.MapId = 1; last.InstanceId = 0;
    assert(port.PrepareDungeonExit(run, 389, 88).empty());
    assert(port.Inspect(run.Group).SafeToDisband);
    // Revalidate bindings at the destructive boundary, not just exit.
    last.PermanentBind = true;
    assert(!RealGroupExecutor(port).Cleanup(run).Clean && DisbandCalls == disbands);
    last.PermanentBind = false;
    assert(RealGroupExecutor(port).Cleanup(run).Clean && DisbandCalls == disbands + 1);
    for (auto const& item : Players)
        assert(!item.second.Bound);
    assert(RealGroupExecutor(port).Cleanup(run).Clean && DisbandCalls == disbands + 1);
    // Repeated rejection is bounded; it cannot starve the remaining members.
    auto retry = Setup();
    retry.Group = RealGroupExecutor(port).Assemble(retry, true).Group;
    retry.State = OperationState::Closing;
    retry.GroupConfirmed = true;
    for (auto& item : Players)
    {
        auto& p = item.second;
        p.MapId = 389; p.InstanceId = 88; p.Location.Dungeon = true; p.Bound = true;
    }
    Players.at(1).AcceptTeleport = false;
    for (unsigned n = 0; n < 3; ++n)
        assert(port.PrepareDungeonExit(retry, 389, 88) == "exit_teleport_rejected");
    for (uint32 guid = 2; guid <= 5; ++guid)
    {
        assert(port.PrepareDungeonExit(retry, 389, 88) == "exit_teleport_requested");
        auto& p = Players.at(guid);
        p.Teleport = p.Location.Dungeon = false;
        p.MapId = 1; p.InstanceId = 0;
    }
    calls = TeleportCalls;
    for (unsigned n = 0; n < 10; ++n)
        assert(port.PrepareDungeonExit(retry, 389, 88) == "exit_retry_budget_exhausted_manual_recovery");
    assert(TeleportCalls == calls && !RealGroupExecutor(port).Cleanup(retry).Clean);
    // Manual/natural recovery may still finish safely once observed.
    auto& stranded = Players.at(1);
    stranded.Location.Dungeon = false; stranded.MapId = 1; stranded.InstanceId = 0;
    assert(port.PrepareDungeonExit(retry, 389, 88).empty());
    assert(RealGroupExecutor(port).Cleanup(retry).Clean);
    // Ordinary entry from a local loaded trigger. No packet for an
    // unconfirmed, distant, ambiguous, human or prebound party.
    auto entranceParty = [&]()
    {
        auto op = Setup();
        for (auto& item : Players)
            item.second.MapId = 1;
        op.Group = RealGroupExecutor(port).Assemble(op, true).Group;
        assert(op.Group);
        op.GroupConfirmed = true;
        return op;
    };
    {
        auto entering = entranceParty();
        auto packets = EntryCalls;
        auto moves = MoveCalls;
        entering.GroupConfirmed = false;
        assert(port.PrepareDungeonEntry(entering, 389, 100).State == EntryState::Failed);
        entering.GroupConfirmed = true;
        Players.at(5).PortalDistance = 151.f;
        assert(port.PrepareDungeonEntry(entering, 389, 100).Reason == "entry_no_local_outdoor_portal");
        Players.at(5).PortalDistance = 10.f;
        Objects.Entrances[777] = {389, 0, 0, 0, 0};
        assert(port.PrepareDungeonEntry(entering, 389, 100).Reason == "entry_ambiguous_outdoor_portal");
        Objects.Entrances.erase(777);
        Players.at(5).Bound = true;
        assert(port.PrepareDungeonEntry(entering, 389, 100).State == EntryState::Failed);
        Players.at(5).Bound = false;
        Players.at(5).Human = true;
        assert(port.PrepareDungeonEntry(entering, 389, 100).State == EntryState::Failed);
        Players.at(5).Human = false;
        assert(EntryCalls == packets && MoveCalls == moves && !port.EntryStarted(entering));
        entering.State = OperationState::Closing;
        assert(!port.PrepareEntryCleanup(entering) && RealGroupExecutor(port).Cleanup(entering).Clean);
    }
    auto ackEntry = [](uint32 guid, uint32 instance = 88u)
    {
        auto& p = Players.at(guid);
        p.Teleport = false;
        p.Location.Dungeon = p.Bound = true;
        p.MapId = 389; p.InstanceId = p.BoundInstance = instance;
    };
    {
        auto entering = entranceParty();
        auto packets = EntryCalls;
        auto moves = MoveCalls;
        Players.at(2).AtPortal = Players.at(3).AtPortal = false;
        assert(port.PrepareDungeonEntry(entering, 389, 100).Reason == "dungeon_entry_approach_requested");
        assert(port.PrepareDungeonEntry(entering, 389, 101).Reason == "dungeon_entry_approach_requested");
        assert(port.PrepareDungeonEntry(entering, 389, 102).Reason == "dungeon_entry_waiting_approach");
        assert(MoveCalls == moves + 2 && EntryCalls == packets);
        Players.at(2).AtPortal = Players.at(3).AtPortal = true;
        assert(port.PrepareDungeonEntry(entering, 389, 103).Reason == "dungeon_entry_portal_requested");
        assert(EntryCalls == ++packets && LastEntryGuid == entering.Leader &&
               port.EntryTransferPending(entering));
        assert(port.PrepareDungeonEntry(entering, 389, 104).Reason == "dungeon_entry_waiting_transfer_ack");
        assert(EntryCalls == packets);
        ackEntry(entering.Leader);
        assert(port.PrepareDungeonEntry(entering, 389, 105).Reason == "dungeon_entry_portal_requested");
        assert(EntryCalls == ++packets && LastEntryGuid == 2);
        // Deadline/cancellation before a DC permit: wait for actual in-flight
        // transfer, then exit only the receipted normal instance.
        entering.State = OperationState::Closing;
        auto exits = TeleportCalls;
        assert(port.PrepareEntryCleanup(entering) == "entry_waiting_transfer_or_world_ack");
        assert(TeleportCalls == exits && !RealGroupExecutor(port).Cleanup(entering).Clean);
        ackEntry(2, 99);
        assert(port.PrepareEntryCleanup(entering) == "entry_wrong_or_unreceipted_instance");
        assert(TeleportCalls == exits);
        ackEntry(2);
        Players.at(2).PermanentBind = true;
        assert(port.PrepareEntryCleanup(entering) == "entry_foreign_or_unreceipted_binding");
        Players.at(2).PermanentBind = false;
        for (uint32 guid : {1u, 2u})
        {
            assert(port.PrepareEntryCleanup(entering) == "exit_teleport_requested");
            assert(TeleportCalls == ++exits && Players.at(guid).Teleport);
            assert(port.PrepareEntryCleanup(entering) == "entry_waiting_transfer_or_world_ack");
            auto& p = Players.at(guid);
            p.Teleport = p.Location.Dungeon = false; p.MapId = 1; p.InstanceId = 0;
        }
        assert(port.PrepareEntryCleanup(entering) == "");
        assert(RealGroupExecutor(port).Cleanup(entering).Clean && !port.EntryStarted(entering));
    }
    {
        auto entering = entranceParty();
        auto packets = EntryCalls;
        Players.at(1).AcceptEntry = false;
        for (uint64 time : {100u, 105u, 110u})
        {
            assert(port.PrepareDungeonEntry(entering, 389, time).Reason == "dungeon_entry_portal_requested");
            assert(port.PrepareDungeonEntry(entering, 389, time + 1).Reason == "dungeon_entry_waiting_request_ack");
        }
        assert(port.PrepareDungeonEntry(entering, 389, 115).Reason == "entry_portal_retry_budget_exhausted");
        assert(EntryCalls == packets + 3);
        entering.State = OperationState::Closing;
        assert(port.PrepareEntryCleanup(entering) == "" && RealGroupExecutor(port).Cleanup(entering).Clean);
    }
    {
        auto entering = entranceParty();
        auto packets = EntryCalls;
        for (uint32 guid = 1; guid <= 5; ++guid)
        {
            assert(port.PrepareDungeonEntry(entering, 389, 100 + guid).Reason == "dungeon_entry_portal_requested");
            assert(EntryCalls == ++packets && LastEntryGuid == guid);
            ackEntry(guid);
        }
        assert(port.PrepareDungeonEntry(entering, 389, 110).State == EntryState::Ready);
        assert(port.Inspect(entering.Group).Map == 389 && port.Inspect(entering.Group).Instance == 88);
        // Handoff invalidates entry proof even after the former leader returns.
        Observer->OnChangeLeader(Groups.Groups.at(entering.Group), {1}, {2});
        assert(!port.EntryStarted(entering));
        entering.State = OperationState::Closing;
        assert(!port.PrepareEntryCleanup(entering) && !RealGroupExecutor(port).Cleanup(entering).Clean);
    }
    std::cout
        << "PASS actual CoreGroupPort.cpp with fake engine APIs: live M1/control/role/level/gear/access/binding gates, "
           "five members/tank leader, local portal/partial-entry tests, human handoff, instance-safe cleanup; no real core group execution\n";
#endif
}
