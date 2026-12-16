#pragma once

// Data/SKSE/Plugins/TogetherTrade.ini
namespace TT
{
	struct Settings
	{
		int  tradeKey{ 0x40 };  // F6 (DirectInput scan code)
		bool showNotifications{ true };

		void Load();

		static Settings& Get() noexcept
		{
			static Settings singleton;
			return singleton;
		}
	};
}
