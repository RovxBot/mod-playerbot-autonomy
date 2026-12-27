#include <cassert>
#include <iostream>
#include <thread>

#include "Operations/OperationCoordinator.h"
#include "Operations/DungeonSelection.h"
#include "Operations/RecoveryLoginFence.h"
#include "Persistence/EnrollmentCache.h"
using namespace PlayerbotAutonomy;

RosterMember Member(std::uint32_t guid, CombatRole role, std::uint32_t guild = 23)
{
    RosterMember m;
    m.Guid = guid;
    m.Account = 100 + guid;
    m.Guild = guild;
    m.Faction = 0;
    m.Class = 1;
    m.Level = 40;
    m.Role = role;
    m.EquippedItemLevel = 50;
    m.ObservedAt = 100;
    m.Managed = m.Dedicated = m.Persistent = m.Identity = m.Online = m.Available = m.EquipmentKnown = true;
    m.HumanControlled = false;
    return m;
}
std::vector<RosterMember> Party()
{
    return {Member(1, CombatRole::Tank), Member(2, CombatRole::Healer), Member(3, CombatRole::Dps),
            Member(4, CombatRole::Dps), Member(5, CombatRole::Dps)};
}
int main()
{
    assert(EvidenceRole(true, false, false, true) == CombatRole::Tank);
    assert(EvidenceRole(false, true, false, true) == CombatRole::Healer);
    assert(EvidenceRole(false, false, true, true) == CombatRole::Dps);
    for (unsigned bits = 0; bits < 8; ++bits)
    {
        assert(EvidenceRole(bits & 1, bits & 2, bits & 4, false) == CombatRole::Unknown);
        if (bits != 1 && bits != 2 && bits != 4)
            assert(EvidenceRole(bits & 1, bits & 2, bits & 4, true) == CombatRole::Unknown);
    }
    RosterRules rules;
    auto party = Party();
    assert(!rules.CrossGuild && PlanParty(party, rules, 23, 0, 100).Complete());
    auto original = party[0];
    auto reject = [&](std::string const& reason)
    {
        assert(RosterRejection(party[0], rules, 23, 0, 100) == reason);
        assert(!PlanParty(party, rules, 23, 0, 100).Complete());
        party[0] = original;
    };
    party[0].Managed = false;
    reject("unmanaged_or_human_guild");
    party[0].Dedicated = false;
    reject("human_selfbot_or_unowned_session");
    party[0].HumanControlled = true;
    reject("human_selfbot_or_unowned_session");
    party[0].Persistent = false;
    reject("m1_not_persistent");
    party[0].Class = 10;
    reject("unknown_or_ineligible_class");
    party[0].Identity = false;
    reject("unknown_identity");
    party[0].ObservedAt = 1;
    reject("stale_roster");
    party[0].ObservedAt = 101;
    reject("stale_roster");
    party[0].Faction = 1;
    reject("incompatible_faction");
    party[0].Guild = 24;
    reject("cross_guild_disabled");
    party[0].Reservation = 77;
    reject("reservation_conflict");
    party[0].Online = false;
    reject("offline");
    party[0].Grouped = true;
    reject("group_conflict");
    party[0].Queued = true;
    reject("queue_conflict");
    party[0].InInstance = true;
    reject("instance_conflict");
    party[0].Available = false;
    reject("unavailable");
    party[0].Level = 10;
    reject("level_mismatch");
    party[0].EquipmentKnown = false;
    reject("inadequate_equipment_evidence");
    party[0].Role = CombatRole::Unknown;
    reject("ambiguous_or_unknown_role");
    party[0].Role = static_cast<CombatRole>(255);
    reject("ambiguous_or_unknown_role");
    party[0].Level = 70;
    assert(PlanParty(party, rules, 23, 0, 100).Reason == "level_mismatch");
    party = Party();
    party[1].Role = CombatRole::Dps;
    assert(PlanParty(party, rules, 23, 0, 100).Reason == "missing_healer");
    party = Party();
    party[0].Role = CombatRole::Dps;
    assert(PlanParty(party, rules, 23, 0, 100).Reason == "missing_tank");
    party = Party();
    party[4].Guild = 24;
    assert(!PlanParty(party, rules, 23, 0, 100).Complete());
    rules.CrossGuild = true;
    assert(PlanParty(party, rules, 23, 0, 100).Complete());
    party.push_back(Member(100, CombatRole::Dps));
    auto preferred = PlanParty(party, rules, 23, 0, 100);
    assert(preferred.Complete());
    for (auto const& m : preferred.Members)
        assert(m.Guild == 23);
    // Compatible alternative must win over an earlier incompatible tank.
    party = Party();
    party[0].Level = 70;
    party.push_back(Member(6, CombatRole::Tank));
    assert(PlanParty(party, rules, 23, 0, 100).Leader == 6);
    party = Party();
    party[4].Guid = 3;
    assert(!PlanParty(party, rules, 23, 0, 100).Complete());
    for (unsigned i = 6; i < 8250; ++i)
        party.push_back(Member(i, CombatRole::Dps));
    auto bounded = PlanParty(party, rules, 23, 0, 100);
    assert(bounded.Reason == "candidate_budget_exceeded" && bounded.Considered == 0);

    EnrollmentCache cache;
    cache.SetEnabled(true);
    cache.SetReady(true);
    for (unsigned guid = 1; guid <= 8; ++guid)
        cache.Put({guid, 100 + guid, 23, 2, EnrollmentState::Persistent, true, true});
    assert(cache.AcquireOperation(1, {1, 2, 3, 4, 5}));
    assert(cache.AcquireOperation(1, {1, 2, 3, 4, 5}));  // idempotent
    assert(!cache.AcquireOperation(2, {6, 7, 8, 1}));
    assert(!cache.OperationOwner(6));  // all or nothing
    assert(!cache.Reserve(1));
    for (unsigned guid = 1; guid <= 5; ++guid)
        assert(cache.ShouldBlock(guid) && cache.LoginBlocked(guid));
    RecoveryLoginFence fence;
    assert(!fence.Allow(1, 100, false));
    fence.Begin(1, 1, 130);
    assert(!fence.Allow(2, 100, false) && !fence.Allow(1, 100, true));
    assert(fence.Allow(1, 100, false));
    assert(!fence.Allow(1, 100, false));  // one ingress only
    fence.FinishIssuance();
    assert(!fence.Allow(2, 101, true) && !fence.Allow(1, 101, false));
    assert(fence.Allow(1, 129, true));
    assert(cache.LoginBlocked(1) && cache.ShouldBlock(1) && cache.OperationOwner(1) == 1);
    assert(!fence.Allow(1, 130, true));  // late holder veto
    fence.Clear();
    assert(!fence.Allow(1, 101, true));
    fence.Begin(1, 2, 160);
    fence.FinishIssuance();
    assert(!fence.Allow(2, 131, false) && !fence.Allow(2, 131, true)); // failed issuance
    fence.Clear();
    cache.ReleaseOperation(2);
    assert(cache.OperationOwner(1) == 1);
    cache.ReleaseOperation(1);
    cache.ReleaseOperation(1);
    assert(!cache.OperationOwner(1) && cache.ShouldBlock(1));  // M1 survives
    assert(cache.Reserve(1));
    assert(!cache.AcquireOperation(2, {1, 2}));
    cache.Release(1);
    bool a = false, b = false;
    std::thread x([&] { a = cache.AcquireOperation(10, {1, 2, 3}); });
    std::thread y([&] { b = cache.AcquireOperation(11, {3, 4, 5}); });
    x.join();
    y.join();
    assert(a != b);
    cache.ReleaseOperation(10);
    cache.ReleaseOperation(11);

    Operation op;
    op.Id = 1;
    op.Guild = 23;
    op.Leader = 1;
    op.Faction = 0;
    op.Members = Party();
    op.CreatedAt = op.ChangedAt = 100;
    op.Deadline = 190;
    op.LeaseUntil = 220;
    for (auto state : {OperationState::Validated, OperationState::Reserved, OperationState::Assembling,
                       OperationState::Active, OperationState::Closing, OperationState::Completed})
    {
        auto next = NextOperation(op, 101, true, true);
        assert(next.State == state && next.Revision == op.Revision + 1 && CanTransition(op.State, next.State));
        op = next;
    }
    assert(SameOperation(op, NextOperation(op, 999, false, false)));
    assert(!CanTransition(OperationState::Completed, OperationState::Proposed));
    assert(!CanTransition(OperationState::Proposed, OperationState::Active));
    for (auto s : {OperationState::Proposed, OperationState::Validated, OperationState::Reserved,
                   OperationState::Assembling, OperationState::Active, OperationState::Closing})
    {
        op.State = s;
        assert(NextOperation(op, 190, true, true).Reason == "operation_timeout");
        assert(NextOperation(op, 101, false, true).State == OperationState::Cancelled);
        assert(NextOperation(op, 101, true, false).State == OperationState::Failed);
        op.State = OperationState::Recovering;
        assert(NextOperation(op, 101, false, false).Reason == "restart_reconciled_no_executor");
    }
    assert(ActiveRunDeadline(100, 1000, 600) == 700);
    assert(ActiveRunDeadline(800, 1000, 600) == 1000);
    assert(ActiveRunDeadline(1000, 1000, 600) == 1000);
    assert(ActiveRunDeadline(UINT64_MAX - 5, UINT64_MAX, 600) == UINT64_MAX);
    OperationSettings settings;
    assert(settings.InnRendezvous && !settings.AutoEntry && settings.AssemblySeconds == 600);
    auto longAssembly = settings;
    longAssembly.AssemblySeconds = 1800;
    assert(longAssembly.Valid());
    longAssembly.AssemblySeconds = 1801;
    assert(!longAssembly.Valid());
    assert(!settings.Enabled && !settings.AssembleGroups && !settings.AutoExit && !settings.AutoEntry && settings.Valid());
    settings.AssembleGroups = true;
    assert(!settings.Valid());
    settings.PilotProfile = 1;
    assert(!settings.Valid());
    settings.PilotGuild = 23;
    assert(settings.Valid());
    settings.RealmMaxExpansion = 1;
    assert(settings.Valid());
    settings.RealmMaxExpansion = 2;
    assert(!settings.Valid());
    settings.RealmMaxExpansion = 1;
    settings.PilotProfile = 574;
    assert(!settings.Valid());
    settings.PilotProfile = 1;
    settings.AutoEntry = true;
    assert(!settings.Valid()); // cannot enter without trusted executor and exit
    settings.TrustedDungeon = settings.AutoExit = true;
    assert(settings.Valid());
    settings.AutoExit = false;
    assert(!settings.Valid());
    settings.AutoExit = true;
    settings.Rules.CrossGuild = true;
    assert(!settings.Valid());
    // Catalog mode intentionally ignores pilot guild/profile, but cannot
    // enable without autonomous entry/exit, trusted execution and same guilds.
    auto catalogSettings = OperationSettings{};
    catalogSettings.CatalogDungeons = true;
    assert(!catalogSettings.Valid());
    catalogSettings.AssembleGroups = catalogSettings.TrustedDungeon = catalogSettings.AutoEntry =
        catalogSettings.AutoExit = true;
    catalogSettings.RealmMaxExpansion = 1;
    assert(catalogSettings.Valid());
    catalogSettings.RealmMaxExpansion = 2;
    assert(!catalogSettings.Valid());
    catalogSettings.RealmMaxExpansion = 1;
    catalogSettings.Rules.CrossGuild = true;
    assert(!catalogSettings.Valid());
    std::vector<DungeonCandidate> catalog{{{2,36,36,1,3},24,0}, {{2,543,543,1,0x80000000u},62,0},
                                          {{2,574,574,2,7},70,0}};
    auto bots = Party();
    for (auto& m : bots) { m.Level = 70; m.EquippedItemLevel = 100; }
    auto access = [](RosterMember const&, DungeonChoice const&) { return true; };
    auto firstMap = PlanCatalogParty(bots, RosterRules{}, catalog, 23, 0, 100, 0, {}, access);
    assert(firstMap.Complete() && firstMap.Route.Map == 36);
    auto nextMap = PlanCatalogParty(bots, RosterRules{}, catalog, 23, 0, 100, 36, {}, access);
    assert(nextMap.Complete() && nextMap.Route.Map == 543 && nextMap.Route.RequiredEncounters == 0x80000000u);
    auto cooldown = PlanCatalogParty(bots, RosterRules{}, catalog, 23, 0, 100, 36, {{543,101}}, access);
    assert(cooldown.Complete() && cooldown.Route.Map == 36);
    auto allowed = PlanCatalogParty(bots, RosterRules{}, catalog, 23, 0, 100, 0, {},
                    [](auto const&, auto const& route) { return route.Map != 36; });
    assert(allowed.Complete() && allowed.Route.Map == 543);
    for (auto& m : bots) m.Guild = 24;
    assert(!PlanCatalogParty(bots, RosterRules{}, catalog, 23, 0, 100, 0, {}, access).Complete());
    auto noHealer = bots;
    for (auto& member : noHealer)
        if (member.Role == CombatRole::Healer)
            member.Role = CombatRole::Dps;
    auto missing = PlanCatalogParty(noHealer, RosterRules{}, catalog, 24, 0, 100, 0, {}, access);
    assert(!missing.Complete() && missing.Tanks == 1 && missing.Healers == 0 && missing.Dps >= 3);
    assert(missing.Rejections.count("catalog_missing_healer"));
    auto another = PlanCatalogParty(bots, RosterRules{}, catalog, 24, 0, 100, 0, {}, access);
    assert(another.Complete() && another.Guild == 24);
    for (auto& m : bots) m.Level = 40;
    assert(PlanCatalogParty(bots, RosterRules{}, catalog, 24, 0, 100, 36, {}, access).Route.Map == 36);
    auto replacement = bots.back(); replacement.Guid = 99; replacement.Account = 199; bots.push_back(replacement);
    auto substitute = PlanCatalogParty(bots, RosterRules{}, catalog, 24, 0, 100, 0, {},
                    [](auto const& m, auto const&) { return m.Guid != 5; });
    assert(substitute.Complete());
    for (auto const& m : substitute.Members) assert(m.Guid != 5);
    std::vector<DungeonCandidate> many;
    for (uint32_t map=1; map<=40; ++map)
        many.push_back({{2,map,map,1,1},20,0});
    unsigned probes = 0;
    auto denied = PlanCatalogParty(bots, RosterRules{}, many, 24, 0, 100, 0, {},
                    [&](auto const&, auto const&) { ++probes; return false; });
    assert(!denied.Complete() && probes <= 30 && denied.CatalogCursor);
    auto same = Operation{}; auto changed = same;
    same.Route = firstMap.Route; changed.Route = nextMap.Route;
    assert(!SameOperation(same,changed));
    std::cout
        << "PASS roles, exclusions, deterministic party planning, bounded load, atomic M1 leases, lifecycle/cleanup\n";
}
