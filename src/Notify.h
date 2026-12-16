#pragma once

#include "Settings.h"

namespace TT
{
	// Game thread only.
	inline void Notify(const std::string& a_text)
	{
		SKSE::log::info("{}", a_text);
		if (Settings::Get().showNotifications) {
			RE::SendHUDMessage::ShowHUDMessage(a_text.c_str(), nullptr, false);
		}
	}

	inline std::string DisplayName(const std::string& a_sender)
	{
		return a_sender.empty() ? "A party member" : a_sender;
	}

	inline std::string FormName(const RE::TESForm* a_form)
	{
		const char* name = a_form ? a_form->GetName() : nullptr;
		if (name && *name) {
			return name;
		}
		const char* edid = a_form ? a_form->GetFormEditorID() : nullptr;
		return (edid && *edid) ? edid : "something";
	}
}
