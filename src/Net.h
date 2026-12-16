#pragma once

#include "STRPMClient.h"

namespace TT::Net
{
	struct Incoming
	{
		std::string          payload;
		std::string          senderName;
		STRPM::ConnectionID  sender{ 0 };
	};

	// Called on an STRPM dispatcher thread, never on the game thread.
	using Handler = std::function<void(Incoming&&)>;

	// Finds STRPM and registers channels. Safe to call repeatedly; returns true once ready.
	bool TryInit();
	[[nodiscard]] bool IsReady() noexcept;

	// True only while we're actually connected to a Skyrim Together server.
	[[nodiscard]] bool IsConnected() noexcept;

	void RegisterChannel(const char* a_channel, Handler a_handler);

	// Called (off the game thread) when another player's character appears in our world.
	void OnPeerJoined(std::function<void()> a_callback);

	// Sends to every other player. Returns false if STRPM is missing or not connected.
	bool Broadcast(const char* a_channel, std::string_view a_payload, std::uint32_t a_flags = STRPM::kReliable | STRPM::kOrdered);

	// Our own name as the other players see it (Skyrim Together username), once known.
	std::string OwnName();

	// Names of party members we've heard from in the last minute (not including us).
	std::vector<std::string> PartyNames();

	// Learns OwnName(): sends a message to ourselves and reads back the name on it.
	void DiscoverOwnName();

	// True once DiscoverOwnName() has heard back (OwnName() is then the real username).
	[[nodiscard]] bool OwnNameKnown();

	// Party members heard from within a_window (not including us).
	std::vector<std::string> PartyNames(std::chrono::seconds a_window);

	// True if a_name sent us anything within a_window.
	[[nodiscard]] bool SeenRecently(const std::string& a_name, std::chrono::seconds a_window);

	// The party member whose character is this actor (looked up through Skyrim Together's
	// stand-in actors), or empty if it isn't one we've heard from.
	std::string NameForActor(RE::FormID a_actor);

	// FormID of the local stand-in actor Skyrim Together uses for a remote player, or 0.
	RE::FormID ResolveProxy(STRPM::ConnectionID a_player);
}
