#include "Settings.h"

namespace TT
{
	namespace
	{
		std::filesystem::path IniPath()
		{
			wchar_t buffer[MAX_PATH]{};
			HMODULE self = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&IniPath), &self);
			GetModuleFileNameW(self, buffer, MAX_PATH);
			return std::filesystem::path(buffer).replace_extension(L".ini");
		}
	}

	void Settings::Load()
	{
		const auto path = IniPath();
		const auto file = path.c_str();
		tradeKey = static_cast<int>(GetPrivateProfileIntW(L"General", L"iHotkey", tradeKey, file));
		showNotifications = GetPrivateProfileIntW(L"General", L"bShowNotifications", 1, file) != 0;
		if (tradeKey <= 0 || tradeKey > 0xFF) {
			tradeKey = 0x40;
		}
		SKSE::log::info("Settings: hotkey={} notifications={} ({})", tradeKey, showNotifications, path.string());
	}
}
