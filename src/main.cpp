#include "ItemCodec.h"
#include "Net.h"
#include "Notify.h"
#include "Settings.h"
#include "State.h"
#include "Trade.h"

#include <spdlog/sinks/basic_file_sink.h>

namespace
{
	constexpr std::uint32_t kSerializationID = 'TTRD';

	void SetupLog()
	{
		auto folder = SKSE::log::log_directory();
		if (!folder) {
			return;
		}
		auto path = *folder / "TogetherTrade.log";
		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
		auto logger = std::make_shared<spdlog::logger>("TogetherTrade", std::move(sink));
		logger->set_level(spdlog::level::info);
		logger->flush_on(spdlog::level::info);
		logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");
		spdlog::set_default_logger(std::move(logger));
	}

	// Resends and "I'm online" every 2 seconds, on the game thread. No hooks needed.
	void StartTicker()
	{
		std::thread([]() {
			while (true) {
				std::this_thread::sleep_for(std::chrono::seconds(2));
				if (TT::State::inGame) {
					SKSE::GetTaskInterface()->AddTask([]() { TT::Trade::Tick(); });
				}
			}
		}).detach();
	}

	void OnGameReady()
	{
		TT::State::inGame = true;
		if (!TT::Net::TryInit()) {
			TT::Notify("TogetherTrade: STR Plugin Messaging API not found - trading is off");
		}
		TT::Net::DiscoverOwnName();
		TT::Trade::OnGameReady();
	}

	void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			TT::Settings::Get().Load();
			TT::Net::RegisterChannel("togethertrade.me.v1", [](TT::Net::Incoming&&) {});  // see Net::DiscoverOwnName
			TT::Trade::Install();
			TT::Net::TryInit();
			StartTicker();
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			TT::State::inGame = false;
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			OnGameReady();
			break;
		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
	SetupLog();
	SKSE::Init(a_skse);
	SKSE::log::info("TogetherTrade {} loading on Skyrim {}", SKSE::PluginDeclaration::GetSingleton()->GetVersion().string("."), a_skse->RuntimeVersion().string("."));

	auto* serialization = SKSE::GetSerializationInterface();
	serialization->SetUniqueID(kSerializationID);
	serialization->SetSaveCallback([](SKSE::SerializationInterface* a_intfc) { TT::Trade::Save(a_intfc); });
	serialization->SetLoadCallback([](SKSE::SerializationInterface* a_intfc) {
		TT::Trade::Revert();
		TT::Trade::Load(a_intfc);
	});
	serialization->SetRevertCallback([](SKSE::SerializationInterface*) {
		TT::ItemCodec::Reset();  // the game rebuilds player-made potions/enchantments on load
		TT::Trade::Revert();
	});

	if (!SKSE::GetMessagingInterface()->RegisterListener(OnSKSEMessage)) {
		SKSE::log::critical("Could not register SKSE message listener");
		return false;
	}
	return true;
}
