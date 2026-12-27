#include "Social/DuelPolicy.h"
#include <cassert>
#include <limits>

using namespace PlayerbotAutonomy;
int main()
{
    DuelSettings s;
    DuelCandidate a{1, 101, 5, 0, 55}, b{2, 102, 6, 0, 57};
    assert(!PracticeMatch(s, a, b));
    s.Enabled = true;
    assert(PracticeMatch(s, a, b)); // independent managed guilds, same faction
    auto other = b;
    other.Account = a.Account;
    assert(!PracticeMatch(s, a, other));
    other = b;
    other.Faction = 1;
    assert(!PracticeMatch(s, a, other));
    other = b;
    other.Level = 71;
    assert(!PracticeMatch(s, a, other));
    other.Level = 49;
    assert(!PracticeMatch(s, a, other));
    for (uint32_t faction = 0; faction < 2; ++faction)
        for (uint32_t i = 0; i < 4; ++i)
        {
            auto x = PracticeXY(s, faction, true, i, 0);
            auto y = PracticeXY(s, faction, true, i, 1);
            assert(std::hypot(x.first - y.first, x.second - y.second) == 5.0f);
            for (uint32_t j = i + 1; j < 4; ++j)
            {
                auto z = PracticeXY(s, faction, true, j, 0);
                assert(std::hypot(x.first - z.first, x.second - z.second) >= 100.0f);
            }
            assert(InDuelArea(s, faction, faction, faction ? 14 : 12, x.first, x.second));
        }
    for (uint32_t i = 0; i < 8; ++i)
        for (uint32_t j = i + 1; j < 8; ++j)
        {
            auto x = PracticeXY(s, 0, false, i);
            auto y = PracticeXY(s, 0, false, j);
            assert(std::hypot(x.first - y.first, x.second - y.second) >= 10.0f);
        }
    s.MaxConcurrent = 8;
    assert(s.Valid());
    s.MaxConcurrent = 9;
    assert(!s.Valid());
    s.MaxConcurrent = 8;
    s.Radius = 99;
    assert(!s.Valid());
}
