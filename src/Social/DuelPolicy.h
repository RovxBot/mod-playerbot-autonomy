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
    uint32_t SpotsPerFaction = 4, WaitingPerFaction = 8;
    uint32_t TravelSeconds = 900, WaitSeconds = 300, RestSeconds = 120;
    float Radius = 160.0f, AllianceX = -9110.0f, AllianceY = 400.0f, HordeX = 1380.0f, HordeY = -4370.0f;

    bool Valid() const
    {
        return IntervalSeconds >= 5 && IntervalSeconds <= 120 && MaxConcurrent >= 1 && MaxConcurrent <= 8 &&
               DuelSeconds >= 15 && DuelSeconds <= 300 && CooldownSeconds >= 60 && CooldownSeconds <= 7200 &&
               MinLevel >= 10 && MinLevel <= MaxLevel && MaxLevel <= 70 && LevelSpread <= 10 &&
               SpotsPerFaction >= 1 && SpotsPerFaction <= 4 && WaitingPerFaction >= 2 && WaitingPerFaction <= 8 &&
               TravelSeconds >= 60 && TravelSeconds <= 1800 && WaitSeconds >= 60 && WaitSeconds <= 900 &&
               RestSeconds >= 30 && RestSeconds <= 300 &&
               std::isfinite(Radius) && Radius >= 100 && Radius <= 250 &&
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
// Waiting positions are reserved individually; four rings are separated by
// at least 110 yards. Each ring has two distinct nearby starting positions.
inline std::pair<float, float> PracticeXY(DuelSettings const& s, uint32_t faction, bool ring,
                                          uint32_t slot, uint32_t side = 0)
{
    float const x = faction == 0 ? s.AllianceX : s.HordeX;
    float const y = faction == 0 ? s.AllianceY : s.HordeY;
    if (ring)
        return {x + (slot % 2 ? 55.0f : -55.0f) + (side ? 2.5f : -2.5f),
                y + (slot / 2 ? 55.0f : -55.0f)};
    return {x + (float(slot % 4) - 1.5f) * 10.0f, y + (slot / 4 ? 10.0f : -10.0f)};
}
inline bool PracticeMatch(DuelSettings const& s, DuelCandidate const& a, DuelCandidate const& b)
{
    return s.Enabled && a.Guid && b.Guid && a.Guid != b.Guid && a.Account && b.Account &&
           a.Account != b.Account && a.Guild && b.Guild && a.Faction == b.Faction && a.Faction <= 1 &&
           a.Level >= s.MinLevel && b.Level >= s.MinLevel && a.Level <= s.MaxLevel && b.Level <= s.MaxLevel &&
           std::max(a.Level, b.Level) - std::min(a.Level, b.Level) <= s.LevelSpread;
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
