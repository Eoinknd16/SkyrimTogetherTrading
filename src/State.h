#pragma once

namespace TT::State
{
	// True once a save is loaded or a new game has started.
	inline std::atomic_bool inGame{ false };
}
