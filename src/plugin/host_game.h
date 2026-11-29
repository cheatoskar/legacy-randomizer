// Which game runs, from the host's game info. TMLoader runs TMNF's exe for United Forever too: the host says
// game TMNF there and, from ABI 1.11 on, variant United (older hosts: no variant, so TMNF).
#pragma once

#include <cstddef>

#include "horizon/horizon_plugin.h"
#include "host.h"

namespace lr {

inline HostGame hostGameOf(const HorizonGameInfo* gi) {
    if (!gi) return HostGame::Unknown;
    switch (gi->game) {
    case HORIZON_GAME_ESWC: return HostGame::Eswc;
    case HORIZON_GAME_SUNRISE: return HostGame::Sunrise;
    case HORIZON_GAME_ORIGINAL: return HostGame::Original;
    case HORIZON_GAME_TMNF: {
        const bool united = gi->size >= offsetof(HorizonGameInfo, variant) + sizeof(gi->variant) && gi->variant == HORIZON_VARIANT_UNITED;
        return united ? HostGame::Tmuf : HostGame::Tmnf;
    }
    case HORIZON_GAME_TMUF: return HostGame::Tmuf;
    default: return HostGame::Unknown;
    }
}

} // namespace lr
