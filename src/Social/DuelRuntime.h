#ifndef PLAYERBOT_AUTONOMY_DUEL_RUNTIME_H
#define PLAYERBOT_AUTONOMY_DUEL_RUNTIME_H

#include "DuelPolicy.h"

namespace PlayerbotAutonomy
{
void ConfigureDuels(DuelSettings settings);
void UpdateDuels(uint32_t diff);
void StopDuels();
}  // namespace PlayerbotAutonomy
#endif
