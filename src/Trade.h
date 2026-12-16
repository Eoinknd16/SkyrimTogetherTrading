#pragma once

// Player trading by parcel. See README.md for how it plays; Trade.cpp for how it works.
namespace TT::Trade
{
	// Call once after kDataLoaded.
	void Install();

	// After a save is loaded or a new game starts.
	void OnGameReady();

	// Every couple of seconds on the game thread: resends anything not yet confirmed.
	void Tick();

	// Save-game record (SKSE co-save).
	void Save(SKSE::SerializationInterface* a_intfc);
	void Load(SKSE::SerializationInterface* a_intfc);
	void Revert();
}
