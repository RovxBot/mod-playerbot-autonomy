#ifndef PLAYERBOT_AUTONOMY_DUNGEON_BRIDGE_H
#define PLAYERBOT_AUTONOMY_DUNGEON_BRIDGE_H
#include "DungeonChoice.h"
#include <optional>
#include <vector>

// Optional companion capability. A source set without dungeon-clear still
// compiles and supports real group assembly, with launch unavailable.
#if __has_include("Integration/DcAutonomyApi.h") && __has_include("Integration/DcAutonomyPilot.h")
#include "Integration/DcAutonomyApi.h"
static_assert(DcAutonomy::Version == 2, "Unsupported trusted dungeon-clear contract version");
#define AUTONOMY_DC_BRIDGE 1
#if __has_include("Integration/DcAutonomyCatalog.h")
#define AUTONOMY_DC_CATALOG 1
#else
#define AUTONOMY_DC_CATALOG 0
#endif
#else
#define AUTONOMY_DC_BRIDGE 0
#define AUTONOMY_DC_CATALOG 0
#endif

namespace PlayerbotAutonomy
{
inline std::vector<DungeonCandidate> CatalogCandidates(std::uint32_t cap)
{
    std::vector<DungeonCandidate> result;
#if AUTONOMY_DC_CATALOG
    if (auto const* provider = DcAutonomy::GetCatalog())
        for (auto const& p : provider->list(cap))
            if (DcAutonomy::CatalogAllowed(p, p.version, p.id, p.map, p.difficulty, cap))
                result.push_back({{p.version, p.id, p.map, cap, p.requiredEncounters}, p.minLevel, p.minItemLevel});
#else
    (void)cap;
#endif
    return result;
}
inline std::optional<DungeonCandidate> ResolveDungeon(DungeonChoice const& route)
{
    if (!route.Valid())
        return std::nullopt;
#if AUTONOMY_DC_BRIDGE
    if (!route.IsCatalog())
    {
        auto const* p = DcAutonomy::FindPilot(route.Version, route.Profile);
        if (p && DcAutonomy::PilotAllowed(p->version, p->id, route.Map, p->difficulty, route.RealmExpansion))
            return DungeonCandidate{route, p->minLevel, p->minItemLevel};
    }
#endif
    if (route.IsCatalog())
        for (auto const& p : CatalogCandidates(route.RealmExpansion))
            if (p.Choice == route)
                return p;
    return std::nullopt;
}
inline bool DungeonEligible(DungeonCandidate const& profile, std::uint32_t level, std::uint32_t itemLevel)
{
    return profile.Choice.Valid() && level >= profile.MinLevel &&
           level <= (profile.Choice.RealmExpansion ? 70u : 60u) && itemLevel >= profile.MinItemLevel;
}
} // namespace PlayerbotAutonomy
#endif
