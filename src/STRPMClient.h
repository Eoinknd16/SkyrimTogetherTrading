#pragma once

// Minimal, independently written declarations of the binary interface exported by
// STR Plugin Messaging API (STRPM) by Caelvanost:
//   https://www.nexusmods.com/skyrimspecialedition/mods/188907
//   https://github.com/Caelvanost/STRPluginMessagingAPI
//
// TogetherSync does not bundle or link STRPM. Players install STRPM separately and
// TogetherSync looks up its exported query functions at runtime. Only the layouts
// needed to call the documented public interface (messaging v2, proxy resolver v1)
// are declared here.

#include <cstddef>
#include <cstdint>

namespace TT::STRPM
{
	using ConnectionID = std::uint64_t;
	using ProxyFormID = std::uint32_t;

	inline constexpr std::uint32_t kMessagingVersion = 2;
	inline constexpr std::uint32_t kResolverVersion = 1;
	inline constexpr std::size_t   kMaxPayloadBytes = 24 * 1024;

	inline constexpr char kQueryMessagingExport[] = "STR_QueryPluginMessagingInterface";
	inline constexpr char kQueryResolverExport[] = "STR_QueryPluginMessagingProxyResolver";
	inline constexpr wchar_t kModuleName[] = L"STRPluginMessagingAPI.dll";

	enum class Result : std::uint32_t
	{
		kOk = 0,
		kNotAvailable = 1,
		kUnsupportedVersion = 2,
		kInvalidArgument = 3,
		kNotConnected = 4,
		kChannelAlreadyRegistered = 5,
		kChannelNotRegistered = 6,
		kPayloadTooLarge = 7,
		kRateLimited = 8,
		kTransportError = 9,
		kTargetNotFound = 10
	};

	enum Flags : std::uint32_t
	{
		kNone = 0,
		kReliable = 1u << 0,
		kOrdered = 1u << 1,
		kAllowLoopback = 1u << 2
	};

	enum class TargetKind : std::uint32_t
	{
		kServer = 1,
		kHost = 2,
		kPlayer = 3,
		kAllPlayers = 4
	};

	struct Target
	{
		TargetKind   kind{ TargetKind::kAllPlayers };
		ConnectionID connectionID{ 0 };
		const char*  displayName{ nullptr };
	};

	struct Sender
	{
		ConnectionID connectionID{ 0 };
		const char*  displayName{ nullptr };
		bool         isHost{ false };
	};

	struct Message
	{
		const char*   channel{ nullptr };
		const void*   data{ nullptr };
		std::size_t   size{ 0 };
		Sender        sender{};
		std::uint32_t flags{ 0 };
		std::uint64_t sequence{ 0 };
	};

	struct ListenerHandle
	{
		std::uint64_t value{ 0 };
	};

	using ReceiveCallback = void(__cdecl*)(const Message*, void*);
	using LogCallback = void(__cdecl*)(const char*, void*);

	struct MessagingInterface
	{
		std::uint32_t version;
		Result(__cdecl* registerChannel)(const char*, ReceiveCallback, void*, ListenerHandle*);
		Result(__cdecl* unregisterChannel)(ListenerHandle);
		Result(__cdecl* send)(const char*, Target, const void*, std::size_t, std::uint32_t);
		Result(__cdecl* getLocalConnectionID)(ConnectionID*);
		Result(__cdecl* setLogCallback)(LogCallback, void*);
		Result(__cdecl* setLocalDisplayName)(const char*);
	};

	enum class ProxyEventType : std::uint32_t
	{
		kAdded = 1,
		kUpdated = 2,
		kRemoved = 3,
		kCleared = 4
	};

	struct ProxyEvent
	{
		ProxyEventType type{ ProxyEventType::kAdded };
		ConnectionID   connectionID{ 0 };
		ProxyFormID    oldFormID{ 0 };
		ProxyFormID    newFormID{ 0 };
	};

	using ProxyCallback = void(__cdecl*)(const ProxyEvent*, void*);

	struct ResolverInterface
	{
		std::uint32_t version;
		Result(__cdecl* resolve)(ConnectionID, ProxyFormID*);
		Result(__cdecl* registerListener)(ProxyCallback, void*);
		Result(__cdecl* unregisterListener)(ProxyCallback, void*);
	};

	using QueryMessagingFn = Result(__cdecl*)(std::uint32_t, const MessagingInterface**);
	using QueryResolverFn = Result(__cdecl*)(std::uint32_t, const ResolverInterface**);

	const char* ToString(Result a_result) noexcept;
}
