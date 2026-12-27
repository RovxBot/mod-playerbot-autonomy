#ifndef PLAYERBOT_AUTONOMY_DUEL_POLICY_H
#define PLAYERBOT_AUTONOMY_DUEL_POLICY_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace PlayerbotAutonomy
{
struct DuelSettings
{
    bool Enabled = false;
    uint32_t IntervalSeconds = 10, MaxConcurrent = 2, DuelSeconds = 120, CooldownSeconds = 600;
    uint32_t MinLevel = 15, MaxLevel = 70, LevelSpread = 5;
    float Radius = 160.0f, AllianceX = -9110.0f, AllianceY = 400.0f, HordeX = 1380.0f, HordeY = -4370.0f;

    bool Valid() const
    {
        return IntervalSeconds >= 5 && IntervalSeconds <= 120 && MaxConcurrent >= 1 && MaxConcurrent <= 4 &&
               DuelSeconds >= 15 && DuelSeconds <= 300 && CooldownSeconds >= 60 && CooldownSeconds <= 7200 &&
               MinLevel >= 10 && MinLevel <= MaxLevel && MaxLevel <= 70 && LevelSpread <= 10 &&
               std::isfinite(Radius) && Radius >= 20 && Radius <= 250 &&
               std::isfinite(AllianceX) && std::isfinite(AllianceY) && std::isfinite(HordeX) && std::isfinite(HordeY);
    }
};
inline bool InDuelArea(DuelSettings const& s, uint32_t faction, uint32_t map, uint32_t zone, float x, float y)
{
    if ((faction == 0 && (map != 0 || zone != 12)) || (faction == 1 && (map != 1 || zone != 14)) || faction > 1)
        return false;
    float const dx = x - (faction == 0 ? s.AllianceX : s.HordeX);
    float const dy = y - (faction == 0 ? s.AllianceY : s.HordeY);
    return dx * dx + dy * dy <= s.Radius * s.Radius;
}
struct DuelCandidate
{
    uint32_t Guid = 0, Account = 0, Guild = 0, Faction = 2, Level = 0, Map = 0, Zone = 0;
    float X = 0, Y = 0, Z = 0;
};
inline std::optional<std::pair<uint32_t, uint32_t>> SelectDuelPair(
    DuelSettings const& s, std::vector<DuelCandidate> candidates, uint32_t cursor)
{
    if (!s.Valid() || !s.Enabled || candidates.size() > 128)
        return std::nullopt;
    std::sort(candidates.begin(), candidates.end(), [](auto const& a, auto const& b) { return a.Guid < b.Guid; });
    auto pivot = std::upper_bound(candidates.begin(), candidates.end(), cursor,
                                  [](uint32_t guid, auto const& c) { return guid < c.Guid; });
    std::rotate(candidates.begin(), pivot, candidates.end());
    auto eligible = [&](DuelCandidate const& c)
    {
        return c.Guid && c.Account && c.Guild && c.Level >= s.MinLevel && c.Level <= s.MaxLevel &&
               InDuelArea(s, c.Faction, c.Map, c.Zone, c.X, c.Y) && std::isfinite(c.Z);
    };
    for (auto const& a : candidates)
    {
        if (!eligible(a))
            continue;
        for (auto const& b : candidates)
        {
            if (!eligible(b) || a.Guid == b.Guid || a.Account == b.Account || a.Guild != b.Guild ||
                a.Faction != b.Faction || a.Map != b.Map || a.Zone != b.Zone ||
                std::max(a.Level, b.Level) - std::min(a.Level, b.Level) > s.LevelSpread)
                continue;
            float const dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
            // Same-side, already nearby. Never teleport or summon anyone.
            if (dx * dx + dy * dy + dz * dz <= 10.0f * 10.0f)
                return std::make_pair(a.Guid, b.Guid);
        }
    }
    return std::nullopt;
}

enum class DuelDecision { Wait, NativeEnded, Cancel, RequestTimeout };
inline DuelDecision EvaluateDuel(bool enabled, bool identity, bool activeFlag, bool receivedFlag,
                                 uint64_t now, uint64_t requestDeadline, uint64_t deadline)
{
    if (!enabled || !identity || now >= deadline)
        return DuelDecision::Cancel;
    if (activeFlag)
        return DuelDecision::Wait;
    if (receivedFlag)
        return DuelDecision::NativeEnded;
    return now >= requestDeadline ? DuelDecision::RequestTimeout : DuelDecision::Wait;
}
}  // namespace PlayerbotAutonomy
#endif
