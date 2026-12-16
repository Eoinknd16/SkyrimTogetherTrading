#pragma once

namespace TT
{
	// A load-order independent reference to a form: "<plugin file>|<local form id hex>".
	// Everyone in the party must run the same plugins (Skyrim Together requires that
	// anyway), but this still keeps working if load-order indices differ.
	struct FormKey
	{
		std::string   file;
		RE::FormID    localID{ 0 };

		[[nodiscard]] static std::optional<FormKey> From(const RE::TESForm* a_form)
		{
			return a_form ? FromID(a_form->GetFormID()) : std::nullopt;
		}

		// The plugin that *added* a form is encoded in its FormID: the top byte is the
		// load-order index (0xFE = light plugin, whose index is the next 12 bits). Don't
		// use TESForm::GetFile(0) for this: for a form another mod has edited it can
		// return the editing mod, which gives a key nobody else can resolve.
		[[nodiscard]] static std::optional<FormKey> FromID(RE::FormID a_id)
		{
			auto* handler = RE::TESDataHandler::GetSingleton();
			if (!handler) {
				return std::nullopt;
			}
			const auto top = static_cast<std::uint8_t>(a_id >> 24);
			if (top == 0xFF) {
				return std::nullopt;  // created at runtime, exists only in this game
			}
			const RE::TESFile* file = nullptr;
			RE::FormID         local = 0;
			if (top == 0xFE) {
				file = handler->LookupLoadedLightModByIndex(static_cast<std::uint16_t>((a_id >> 12) & 0xFFF));
				local = a_id & 0xFFF;
			} else {
				file = handler->LookupLoadedModByIndex(top);
				local = a_id & 0xFFFFFF;
			}
			if (!file) {
				return std::nullopt;
			}
			return FormKey{ std::string(file->GetFilename()), local };
		}

		template <class T>
		[[nodiscard]] T* Resolve() const
		{
			auto* form = ResolveForm();
			return form ? form->As<T>() : nullptr;
		}

		// Finds the form this key names, or nullptr. Never guesses: a wrong match here
		// would make the sync act on an unrelated object (delete a vanilla container,
		// set stages on the wrong quest...), which is far worse than doing nothing.
		[[nodiscard]] RE::TESForm* ResolveForm() const
		{
			auto* handler = RE::TESDataHandler::GetSingleton();
			if (!handler) {
				return nullptr;
			}
			// LookupModByName covers every plugin, light (ESL) ones included.
			// (LookupLoadedModByName only searches regular plugins, so ESL plugins never matched.)
			const auto* plugin = handler->LookupModByName(file);
			if (!plugin || plugin->GetCompileIndex() == 0xFF) {
				return nullptr;  // that plugin isn't loaded in this game
			}

			// Build the ID from where the game actually loaded the plugin. An ESL-flagged
			// plugin can sit in a full slot (it then has a normal index, not 0xFE), so the
			// header flag alone can't be trusted.
			const auto index = plugin->GetCompileIndex();
			RE::FormID id = 0;
			if (index == 0xFE) {
				if (localID > 0xFFF) {
					return OldStyle(plugin);
				}
				id = 0xFE000000 | (static_cast<RE::FormID>(plugin->GetSmallFileCompileIndex()) << 12) | localID;
			} else if (index != 0xFF) {
				if (localID > 0xFFFFFF) {
					return OldStyle(plugin);
				}
				id = (static_cast<RE::FormID>(index) << 24) | localID;
			} else {
				return nullptr;
			}

			auto* form = RE::TESForm::LookupByID(id);
			// It must really come from that plugin.
			if (form && (!form->GetFile(0) || form->GetFile(0) == plugin)) {
				return form;
			}
			return OldStyle(plugin);
		}

	private:
		// Keys written by TogetherSync 0.1-0.7 could name the mod that *edited* a form,
		// with its complete ID. Accept that only if the named mod really edits the form.
		[[nodiscard]] RE::TESForm* OldStyle(const RE::TESFile* a_file) const
		{
			if (localID <= 0xFFF) {
				return nullptr;
			}
			auto* form = RE::TESForm::LookupByID(localID);
			if (!form || !form->sourceFiles.array) {
				return nullptr;
			}
			for (auto* source : *form->sourceFiles.array) {
				if (source == a_file) {
					return form;
				}
			}
			return nullptr;
		}

	public:
		[[nodiscard]] std::string ToString() const
		{
			return std::format("{}|{:X}", file, localID);
		}

		// Parses "<file>|<hex>" taken from the front of a field list.
		[[nodiscard]] static std::optional<FormKey> Parse(std::string_view a_file, std::string_view a_hex)
		{
			if (a_file.empty() || a_hex.empty()) {
				return std::nullopt;
			}
			RE::FormID id{};
			const auto [ptr, ec] = std::from_chars(a_hex.data(), a_hex.data() + a_hex.size(), id, 16);
			if (ec != std::errc{}) {
				return std::nullopt;
			}
			return FormKey{ std::string(a_file), id };
		}
	};

	// Splits on '|'. Plugin file names cannot contain '|' on Windows.
	inline std::vector<std::string_view> SplitFields(std::string_view a_text)
	{
		std::vector<std::string_view> out;
		std::size_t                   start = 0;
		while (true) {
			const auto pos = a_text.find('|', start);
			out.push_back(a_text.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
			if (pos == std::string_view::npos) {
				break;
			}
			start = pos + 1;
		}
		return out;
	}

	inline std::string Lower(std::string_view a_text)
	{
		std::string out(a_text);
		std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return out;
	}
}
