#include "Net.h"

namespace TT::STRPM
{
	const char* ToString(Result a_result) noexcept
	{
		switch (a_result) {
		case Result::kOk:                       return "ok";
		case Result::kNotAvailable:             return "not available";
		case Result::kUnsupportedVersion:       return "unsupported version";
		case Result::kInvalidArgument:          return "invalid argument";
		case Result::kNotConnected:             return "not connected";
		case Result::kChannelAlreadyRegistered: return "channel already registered";
		case Result::kChannelNotRegistered:     return "channel not registered";
		case Result::kPayloadTooLarge:          return "payload too large";
		case Result::kRateLimited:              return "rate limited";
		case Result::kTransportError:           return "transport error";
		case Result::kTargetNotFound:           return "target not found";
		default:                                return "unknown";
		}
	}
}

namespace TT::Net
{
	namespace
	{
		struct Channel
		{
			std::string            name;
			Handler                handler;
			STRPM::ListenerHandle  handle{};
			bool                   registered{ false };
		};

		std::mutex                               g_lock;
		const STRPM::MessagingInterface*         g_api{ nullptr };
		const STRPM::ResolverInterface*          g_resolver{ nullptr };
		std::vector<std::unique_ptr<Channel>>    g_channels;
		std::vector<std::function<void()>>       g_peerCallbacks;
		bool                                     g_resolverHooked{ false };
		std::string                              g_ownName;
		std::uint64_t                            g_whoAmINonce{ 0 };
		std::map<STRPM::ConnectionID, std::pair<std::string, std::chrono::steady_clock::time_point>> g_seen;
		constexpr char                           kMeChannel[] = "togethertrade.me.v1";
		bool                                     g_warnedMissing{ false };

		HMODULE FindModule()
		{
			if (auto module = GetModuleHandleW(STRPM::kModuleName)) {
				return module;
			}
			// SKSE normally loads STRPM itself; fall back to the file next to our own DLL.
			wchar_t buffer[MAX_PATH]{};
			HMODULE self = nullptr;
			GetModuleHandleExW(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&FindModule),
				&self);
			GetModuleFileNameW(self, buffer, MAX_PATH);
			const auto path = std::filesystem::path(buffer).parent_path() / STRPM::kModuleName;
			return std::filesystem::exists(path) ? LoadLibraryW(path.c_str()) : nullptr;
		}

		void __cdecl OnReceive(const STRPM::Message* a_message, void* a_user)
		{
			if (!a_message || !a_message->data || a_message->size == 0 || !a_user) {
				return;
			}
			const auto* channel = static_cast<const Channel*>(a_user);
			Incoming in;
			in.payload.assign(static_cast<const char*>(a_message->data), a_message->size);
			in.senderName = a_message->sender.displayName ? a_message->sender.displayName : "";
			in.sender = a_message->sender.connectionID;
			if (!in.senderName.empty()) {
				std::scoped_lock lock(g_lock);
				if (std::string_view(channel->name) == kMeChannel) {
					// Our own WHOAMI coming back: the name on it is ours.
					std::uint64_t nonce{};
					const std::string_view text = in.payload;
					if (text.starts_with("ME|") &&
						std::from_chars(text.data() + 3, text.data() + text.size(), nonce).ec == std::errc{} && nonce == g_whoAmINonce) {
						g_ownName = in.senderName;
						SKSE::log::info("Our name in the party is '{}'", g_ownName);
					}
					return;
				}
				g_seen[in.sender] = { in.senderName, std::chrono::steady_clock::now() };
			}
			try {
				channel->handler(std::move(in));
			} catch (const std::exception& e) {
				SKSE::log::error("Handler for {} threw: {}", channel->name, e.what());
			}
		}

		void __cdecl OnProxyEvent(const STRPM::ProxyEvent* a_event, void*)
		{
			if (!a_event || a_event->type != STRPM::ProxyEventType::kAdded) {
				return;
			}
			std::vector<std::function<void()>> callbacks;
			{
				std::scoped_lock lock(g_lock);
				callbacks = g_peerCallbacks;
			}
			for (auto& cb : callbacks) {
				cb();
			}
		}

		// g_lock must be held.
		void RegisterPending()
		{
			if (!g_api) {
				return;
			}
			for (auto& channel : g_channels) {
				if (channel->registered) {
					continue;
				}
				const auto result = g_api->registerChannel(channel->name.c_str(), &OnReceive, channel.get(), &channel->handle);
				if (result == STRPM::Result::kOk || result == STRPM::Result::kChannelAlreadyRegistered) {
					channel->registered = true;
					SKSE::log::info("Registered channel {}", channel->name);
				} else {
					SKSE::log::error("Could not register channel {}: {}", channel->name, STRPM::ToString(result));
				}
			}
		}
	}

	namespace
	{
		bool TryInitLocked();
	}

	bool TryInit()
	{
		bool ready = false;
		{
			std::scoped_lock lock(g_lock);
			ready = TryInitLocked();
		}
		// registerListener replays existing players synchronously into OnProxyEvent,
		// which takes g_lock, so it must run with the lock released.
		const STRPM::ResolverInterface* resolver = nullptr;
		{
			std::scoped_lock lock(g_lock);
			if (ready && g_resolver && !g_resolverHooked) {
				g_resolverHooked = true;
				resolver = g_resolver;
			}
		}
		if (resolver && resolver->registerListener(&OnProxyEvent, nullptr) != STRPM::Result::kOk) {
			SKSE::log::warn("Could not subscribe to STRPM player events; catch-up on join is disabled");
		}
		return ready;
	}

	namespace
	{
	bool TryInitLocked()
	{
		if (g_api) {
			RegisterPending();
			return true;
		}

		const auto module = FindModule();
		if (!module) {
			if (!g_warnedMissing) {
				SKSE::log::error("STRPluginMessagingAPI.dll not found. Install STR Plugin Messaging API (Nexus mod 188907).");
				g_warnedMissing = true;
			}
			return false;
		}

		auto query = reinterpret_cast<STRPM::QueryMessagingFn>(GetProcAddress(module, STRPM::kQueryMessagingExport));
		if (!query) {
			SKSE::log::error("STRPM is loaded but does not export {}", STRPM::kQueryMessagingExport);
			return false;
		}
		const STRPM::MessagingInterface* api = nullptr;
		if (const auto result = query(STRPM::kMessagingVersion, &api); result != STRPM::Result::kOk || !api) {
			SKSE::log::error("STRPM messaging interface v{} unavailable: {}", STRPM::kMessagingVersion, STRPM::ToString(result));
			return false;
		}
		g_api = api;
		SKSE::log::info("Connected to STR Plugin Messaging API (interface v{})", api->version);

		if (auto queryResolver = reinterpret_cast<STRPM::QueryResolverFn>(GetProcAddress(module, STRPM::kQueryResolverExport))) {
			const STRPM::ResolverInterface* resolver = nullptr;
			if (queryResolver(STRPM::kResolverVersion, &resolver) == STRPM::Result::kOk && resolver) {
				g_resolver = resolver;
			}
		}
		if (!g_resolver) {
			SKSE::log::warn("STRPM proxy resolver unavailable; catch-up on join is disabled");
		}

		RegisterPending();
		return true;
	}
	}

	bool IsReady() noexcept
	{
		std::scoped_lock lock(g_lock);
		return g_api != nullptr;
	}

	bool IsConnected() noexcept
	{
		const STRPM::MessagingInterface* api = nullptr;
		{
			std::scoped_lock lock(g_lock);
			api = g_api;
		}
		if (!api || !api->getLocalConnectionID) {
			return false;
		}
		STRPM::ConnectionID id = 0;
		return api->getLocalConnectionID(&id) == STRPM::Result::kOk && id != 0;
	}

	void RegisterChannel(const char* a_channel, Handler a_handler)
	{
		std::scoped_lock lock(g_lock);
		auto channel = std::make_unique<Channel>();
		channel->name = a_channel;
		channel->handler = std::move(a_handler);
		g_channels.push_back(std::move(channel));
		RegisterPending();
	}

	void OnPeerJoined(std::function<void()> a_callback)
	{
		std::scoped_lock lock(g_lock);
		g_peerCallbacks.push_back(std::move(a_callback));
	}

	std::string OwnName()
	{
		{
			std::scoped_lock lock(g_lock);
			if (!g_ownName.empty()) {
				return g_ownName;
			}
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		const char* name = player ? player->GetName() : nullptr;
		return name ? name : "";
	}

	std::vector<std::string> PartyNames()
	{
		std::vector<std::string> names;
		const auto               now = std::chrono::steady_clock::now();
		std::scoped_lock         lock(g_lock);
		for (const auto& [id, entry] : g_seen) {
			if (now - entry.second < std::chrono::minutes(1) && entry.first != g_ownName &&
				std::ranges::find(names, entry.first) == names.end()) {
				names.push_back(entry.first);
			}
		}
		return names;
	}

	bool OwnNameKnown()
	{
		std::scoped_lock lock(g_lock);
		return !g_ownName.empty();
	}

	std::vector<std::string> PartyNames(std::chrono::seconds a_window)
	{
		std::vector<std::string> names;
		const auto               now = std::chrono::steady_clock::now();
		std::scoped_lock         lock(g_lock);
		for (const auto& [id, entry] : g_seen) {
			if (now - entry.second < a_window && entry.first != g_ownName &&
				std::ranges::find(names, entry.first) == names.end()) {
				names.push_back(entry.first);
			}
		}
		std::ranges::sort(names);
		return names;
	}

	bool SeenRecently(const std::string& a_name, std::chrono::seconds a_window)
	{
		const auto       now = std::chrono::steady_clock::now();
		std::scoped_lock lock(g_lock);
		return std::ranges::any_of(g_seen, [&](const auto& a_entry) {
			return a_entry.second.first == a_name && now - a_entry.second.second < a_window;
		});
	}

	std::string NameForActor(RE::FormID a_actor)
	{
		if (a_actor == 0) {
			return {};
		}
		std::vector<std::pair<STRPM::ConnectionID, std::string>> candidates;
		{
			const auto       now = std::chrono::steady_clock::now();
			std::scoped_lock lock(g_lock);
			for (const auto& [id, entry] : g_seen) {
				if (now - entry.second < std::chrono::minutes(10) && entry.first != g_ownName) {
					candidates.emplace_back(id, entry.first);
				}
			}
		}
		for (const auto& [id, name] : candidates) {
			if (ResolveProxy(id) == a_actor) {
				return name;
			}
		}
		return {};
	}

	void DiscoverOwnName()
	{
		std::uint64_t nonce = 0;
		{
			std::scoped_lock lock(g_lock);
			if (!g_whoAmINonce) {
				g_whoAmINonce = std::random_device{}() * 0x100000000ull + std::random_device{}() + 1;
			}
			nonce = g_whoAmINonce;
		}
		Broadcast(kMeChannel, std::format("ME|{}", nonce), STRPM::kReliable | STRPM::kAllowLoopback);
	}

	RE::FormID ResolveProxy(STRPM::ConnectionID a_player)
	{
		const STRPM::ResolverInterface* resolver = nullptr;
		{
			std::scoped_lock lock(g_lock);
			resolver = g_resolver;
		}
		STRPM::ProxyFormID formID = 0;
		if (resolver && resolver->resolve(a_player, &formID) == STRPM::Result::kOk) {
			return formID;
		}
		return 0;
	}

	bool Broadcast(const char* a_channel, std::string_view a_payload, std::uint32_t a_flags)
	{
		const STRPM::MessagingInterface* api = nullptr;
		{
			std::scoped_lock lock(g_lock);
			api = g_api;
		}
		if (!api) {
			return false;
		}
		// Offline: don't push messages into Skyrim Together at all (it just fails and
		// floods its log several times a second).
		if (!IsConnected()) {
			return false;
		}
		if (a_payload.size() > STRPM::kMaxPayloadBytes) {
			SKSE::log::error("Payload for {} too large ({} bytes)", a_channel, a_payload.size());
			return false;
		}
		const STRPM::Target target{ STRPM::TargetKind::kAllPlayers, 0, nullptr };
		const auto result = api->send(a_channel, target, a_payload.data(), a_payload.size(), a_flags);
		if (result != STRPM::Result::kOk) {
			SKSE::log::debug("Send on {} failed: {}", a_channel, STRPM::ToString(result));
			return false;
		}
		return true;
	}
}
