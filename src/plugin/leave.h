// Leaving a map: what a return_to_menu answer means for the run (unit tested in test/core_test.cpp).
//
// TMNF/TMUF: Horizon Client 0.3.4 leaves like the player's own Esc > Quit, in the race and on the end screen. Older
// hosts answer "not supported"; with Competition Patch loaded the host refuses ("blocked"), because it writes no game
// memory then. In both cases the player quits the map himself and the HUD says so in one sentence.
#pragma once
#include "host.h"

namespace lr {

enum class Leave { Sent, Manual, Retry, Error };

inline Leave leaveOutcome(HostResult r, bool forever) {
    switch (r) {
    case HostResult::Ok: return Leave::Sent;
    case HostResult::NotSupported: return Leave::Manual;
    case HostResult::BlockedOnline: return forever ? Leave::Manual : Leave::Error;
    case HostResult::WrongState:  // the game is busy with its own race status (finish, restart): a moment later
    case HostResult::Busy: return Leave::Retry;
    default: return Leave::Error;
    }
}

inline const char* manualLeaveNotice(bool goal) {
    return goal ? "Goal reached. Quit the map (Esc > Quit) for the next one." : "Quit the map (Esc > Quit) for the next one.";
}

} // namespace lr
