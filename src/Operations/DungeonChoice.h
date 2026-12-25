#ifndef PLAYERBOT_AUTONOMY_DUNGEON_CHOICE_H
#define PLAYERBOT_AUTONOMY_DUNGEON_CHOICE_H
#include <cstdint>

namespace PlayerbotAutonomy
{
// Immutable durable selection. The all-zero value is reserved for simulation
// and pre-catalog migrated operations (cleanup only, never a fresh launch).
struct DungeonChoice
{
    std::uint32_t Version = 0, Profile = 0, Map = 0, RealmExpansion = 0, RequiredEncounters = 0;
    bool Empty() const { return !Version && !Profile && !Map && !RealmExpansion && !RequiredEncounters; }
    bool IsCatalog() const { return Version == 2; }
    bool Valid() const
    {
        if (RealmExpansion > 1)
            return false;
        return (Version == 1 && Profile == 1 && Map == 389 && !RequiredEncounters) ||
               (IsCatalog() && Map && Profile == Map && RequiredEncounters);
    }
    bool operator==(DungeonChoice const& other) const
    {
        return Version == other.Version && Profile == other.Profile && Map == other.Map &&
               RealmExpansion == other.RealmExpansion && RequiredEncounters == other.RequiredEncounters;
    }
};
struct DungeonCandidate
{
    DungeonChoice Choice;
    std::uint32_t MinLevel = 0, MinItemLevel = 0;
};
inline DungeonChoice LegacyDungeon(std::uint32_t cap) { return {1, 1, 389, cap, 0}; }
} // namespace PlayerbotAutonomy
#endif
