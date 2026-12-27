#include "Social/DuelPolicy.h"
#include <cassert>
#include <limits>

using namespace PlayerbotAutonomy;
int main()
{
    DuelSettings s;
    DuelCandidate a{1, 101, 5, 0, 55, 0, 12, -9110, 400, 92};
    DuelCandidate b{2, 102, 5, 0, 57, 0, 12, -9112, 403, 92};
    assert(!SelectDuelPair(s, {a, b}, 0));
    s.Enabled = true;
    auto pair = SelectDuelPair(s, {a, b}, 0);
    assert(pair && pair->first == a.Guid && pair->second == b.Guid);
    pair = SelectDuelPair(s, {a, b}, 1);
    assert(pair && pair->first == b.Guid);
    auto reject = [&](DuelCandidate other) { assert(!SelectDuelPair(s, {a, other}, 0)); };
    auto other = b;
    other.Account = a.Account;
    reject(other);
    other = b;
    other.Guild = a.Guild + 1;
    reject(other);
    other = b;
    other.Faction = 1;
    reject(other);
    other = b;
    other.Zone = 1519;
    reject(other);
    other = b;
    other.Level = 71;
    reject(other);
    other = b;
    other.Level = 49;
    reject(other);
    other = b;
    other.X += 15;
    reject(other);
    other = b;
    other.Z = std::numeric_limits<float>::quiet_NaN();
    reject(other);
    assert(InDuelArea(s, 1, 1, 14, 1380, -4370));
    assert(!InDuelArea(s, 1, 0, 14, 1380, -4370));
    assert(!InDuelArea(s, 1, 1, 14, 2000, -4370));
    assert(!SelectDuelPair(s, std::vector<DuelCandidate>(129, a), 0));
    assert(EvaluateDuel(true, true, false, false, 5, 10, 120) == DuelDecision::Wait);
    assert(EvaluateDuel(true, true, false, false, 10, 10, 120) == DuelDecision::RequestTimeout);
    assert(EvaluateDuel(true, true, true, true, 10, 10, 120) == DuelDecision::Wait);
    assert(EvaluateDuel(true, true, false, true, 10, 10, 120) == DuelDecision::NativeEnded);
    assert(EvaluateDuel(false, true, true, true, 10, 10, 120) == DuelDecision::Cancel);
    assert(EvaluateDuel(true, false, true, true, 10, 10, 120) == DuelDecision::Cancel);
    assert(EvaluateDuel(true, true, true, true, 120, 10, 120) == DuelDecision::Cancel);
    s.Radius = 251;
    assert(!s.Valid());
    s.Radius = 160;
    s.MaxConcurrent = 5;
    assert(!s.Valid());
}
