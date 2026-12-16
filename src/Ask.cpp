#include "Ask.h"

namespace TT
{
	namespace
	{
		class Callback final : public RE::IMessageBoxCallback
		{
		public:
			explicit Callback(std::function<void(std::size_t)> a_fn) :
				_fn(std::move(a_fn))
			{}

			void operator()(std::uint8_t a_button) override
			{
				// Run outside the menu's own processing, on the game thread.
				SKSE::GetTaskInterface()->AddTask([fn = _fn, a_button]() {
					if (fn) {
						fn(a_button);
					}
				});
			}

		private:
			std::function<void(std::size_t)> _fn;
		};
	}

	void Ask(const std::string& a_text, const std::vector<std::string>& a_buttons, std::function<void(std::size_t)> a_onAnswer)
	{
		RE::BSTArray<RE::BSString> buttons;
		for (const auto& text : a_buttons) {
			buttons.push_back(RE::BSString(text.c_str()));
		}
		RE::BSTSmartPointer<RE::IMessageBoxCallback> callback{ new Callback(std::move(a_onAnswer)) };
		if (!RE::MessageBoxMenu::Create(RE::BSString(a_text.c_str()), callback, 0, RE::WARNING_TYPES::kDefault,
				RE::UI_DEPTH_PRIORITY::kMessage, buttons)) {
			SKSE::log::error("Could not show a message box");
		}
	}
}
