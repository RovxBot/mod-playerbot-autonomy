#ifndef PLAYERBOT_AUTONOMY_DUNGEON_SELECTION_H
#define PLAYERBOT_AUTONOMY_DUNGEON_SELECTION_H
#include "RosterPlanner.h"
#include <algorithm>
#include <set>

namespace PlayerbotAutonomy
{
// Rotate deterministically after the last attempted map, without starving
// lower-level choices or assuming winning an encounter is an admission gate.
// Live access is checked for selected members only; a rejected candidate can
// be replaced. Work is bounded per profile and by the existing roster cap.
template<class Access>
PartyPlan PlanCatalogParty(std::vector<RosterMember> const& roster, RosterRules rules,
                           std::vector<DungeonCandidate> profiles, std::uint32_t guild,
                           std::uint32_t faction, std::uint64_t now, std::uint32_t afterMap,
                           std::map<std::uint32_t, std::uint64_t> const& cooldowns, Access access)
{
    std::sort(profiles.begin(), profiles.end(), [](auto const& a, auto const& b) { return a.Choice.Map < b.Choice.Map; });
    auto start = std::upper_bound(profiles.begin(), profiles.end(), afterMap,
                                 [](auto map, auto const& p) { return map < p.Choice.Map; });
    std::rotate(profiles.begin(), start, profiles.end());
    PartyPlan unavailable;
    unavailable.Guild = guild;
    unavailable.Faction = faction;
    unavailable.Reason = "no_eligible_catalog_dungeon_or_party";
    unsigned probes = 0, bestRoles = 0;
    bool haveRosterEvidence = false;
    for (auto const& profile : profiles)
    {
        auto const& route = profile.Choice;
        auto cooldown = cooldowns.find(route.Map);
        if (!route.Valid() || !route.IsCatalog() || !profile.MinLevel ||
            (cooldown != cooldowns.end() && cooldown->second > now))
            continue;
        auto constrained = rules;
        constrained.CrossGuild = false;
        constrained.MinLevel = std::max(constrained.MinLevel, profile.MinLevel);
        constrained.MaxLevel = std::min(constrained.MaxLevel, route.RealmExpansion ? 70u : 60u);
        constrained.MinItemLevel = std::max(constrained.MinItemLevel, profile.MinItemLevel);
        if (!constrained.Valid())
            continue;
        // Use one bounded cached party search; replace denied candidates with
        // other naturally eligible roster members before moving to another map.
        auto candidates = roster;
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
            auto plan = PlanParty(candidates, constrained, guild, faction, now);
            if (!plan.Complete())
            {
                ++unavailable.Rejections["catalog_" + plan.Reason];
                unsigned const roles = std::min(plan.Tanks, 1u) + std::min(plan.Healers, 1u) +
                                       std::min(plan.Dps, 3u);
                if (!haveRosterEvidence || roles > bestRoles ||
                    (roles == bestRoles && plan.Considered > unavailable.Considered))
                {
                    haveRosterEvidence = true;
                    bestRoles = roles;
                    unavailable.Tanks = plan.Tanks;
                    unavailable.Healers = plan.Healers;
                    unavailable.Dps = plan.Dps;
                    unavailable.Considered = plan.Considered;
                }
                // A member may be rejected for every profile. Report maximum
                // per-profile counts, not a multiplied count of distinct bots.
                for (auto const& rejected : plan.Rejections)
                {
                    auto& count = unavailable.Rejections["roster_" + rejected.first];
                    count = std::max(count, rejected.second);
                }
                break;
            }
            if (probes + plan.Members.size() > 30)
            {
                ++unavailable.Rejections["catalog_access_probe_budget"];
                return unavailable;
            }
            unavailable.Tanks = plan.Tanks;
            unavailable.Healers = plan.Healers;
            unavailable.Dps = plan.Dps;
            unavailable.Considered = plan.Considered;
            haveRosterEvidence = true;
            bestRoles = 5;
            probes += plan.Members.size();
            unavailable.CatalogCursor = route.Map;
            std::set<std::uint32_t> denied;
            for (auto const& member : plan.Members)
                if (!access(member, route))
                    denied.insert(member.Guid);
            if (denied.empty())
            {
                plan.Route = route;
                plan.CatalogCursor = route.Map;
                return plan;
            }
            unavailable.Rejections["ordinary_catalog_member_access_denied"] += denied.size();
            candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                             [&](auto const& m) { return denied.count(m.Guid); }), candidates.end());
        }
    }
    return unavailable;
}
} // namespace PlayerbotAutonomy
#endif
