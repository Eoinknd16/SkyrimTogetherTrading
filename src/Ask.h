#pragma once

// A pop-up with buttons (the game's own message box), answered on the game thread.
namespace TT
{
	// a_onAnswer gets the index of the button pressed. Game thread only.
	void Ask(const std::string& a_text, const std::vector<std::string>& a_buttons, std::function<void(std::size_t)> a_onAnswer);
}
