#include "ItemCodec.h"

#include "FormKey.h"
#include "Notify.h"

namespace TT::ItemCodec
{
	namespace
	{
		// Things this game created to match someone else's item, reused for identical
		// items. The potion pointers are kept forever so the game never frees them.
		std::mutex                                                          g_lock;
		std::map<std::string, RE::AlchemyItem*>                             g_potions;
		std::vector<RE::BSTSmartPointer<RE::AlchemyItem, RE::BGSCreatedObjectManager::BSTCreatedObjectSmartPointerPolicy>> g_keepAlive;
		std::map<std::string, RE::EnchantmentItem*>                         g_enchantments;

		constexpr std::string_view kSpecial = "%|#/;,\n=";

		std::string Escape(std::string_view a_text)
		{
			std::string out;
			for (const char c : a_text) {
				if (kSpecial.find(c) != std::string_view::npos) {
					out += std::format("%{:02X}", static_cast<unsigned char>(c));
				} else {
					out.push_back(c);
				}
			}
			return out;
		}

		std::string Unescape(std::string_view a_text)
		{
			std::string out;
			for (std::size_t i = 0; i < a_text.size(); ++i) {
				if (a_text[i] == '%' && i + 2 < a_text.size()) {
					unsigned value = 0;
					if (std::from_chars(a_text.data() + i + 1, a_text.data() + i + 3, value, 16).ec == std::errc{}) {
						out.push_back(static_cast<char>(value));
						i += 2;
						continue;
					}
				}
				out.push_back(a_text[i]);
			}
			return out;
		}

		std::vector<std::string_view> Split(std::string_view a_text, char a_sep)
		{
			std::vector<std::string_view> out;
			std::size_t                   start = 0;
			while (true) {
				const auto pos = a_text.find(a_sep, start);
				out.push_back(a_text.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
				if (pos == std::string_view::npos) {
					break;
				}
				start = pos + 1;
			}
			return out;
		}

		template <class T>
		std::optional<T> Number(std::string_view a_text)
		{
			T value{};
			if (std::from_chars(a_text.data(), a_text.data() + a_text.size(), value).ec != std::errc{}) {
				return std::nullopt;
			}
			return value;
		}

		// "<escaped plugin>/<hex>"
		std::string FormRef(const RE::TESForm* a_form)
		{
			auto key = FormKey::From(a_form);
			return key ? std::format("{}/{:X}", Escape(key->file), key->localID) : std::string{};
		}

		template <class T>
		T* ResolveRef(std::string_view a_file, std::string_view a_hex)
		{
			auto key = FormKey::Parse(Unescape(a_file), a_hex);
			return key ? key->Resolve<T>() : nullptr;
		}

		// ---- effects ----

		std::string EncodeEffects(const RE::MagicItem* a_item)
		{
			std::string out;
			for (const auto* effect : a_item->effects) {
				if (!effect || !effect->baseEffect) {
					continue;
				}
				const auto ref = FormRef(effect->baseEffect);
				if (ref.empty()) {
					return {};
				}
				out += std::format("{}{},{:g},{},{}", out.empty() ? "" : ";", ref, effect->effectItem.magnitude,
					effect->effectItem.area, effect->effectItem.duration);
			}
			return out;
		}

		bool DecodeEffects(std::string_view a_text, RE::BSTArray<RE::Effect>& a_out)
		{
			for (const auto entry : Split(a_text, ';')) {
				const auto parts = Split(entry, ',');
				if (parts.size() < 4) {
					return false;
				}
				const auto ref = Split(parts[0], '/');
				auto*      base = ref.size() >= 2 ? ResolveRef<RE::EffectSetting>(ref[0], ref[1]) : nullptr;
				const auto mag = Number<float>(parts[1]);
				const auto area = Number<std::uint32_t>(parts[2]);
				const auto dur = Number<std::uint32_t>(parts[3]);
				if (!base || !mag || !area || !dur) {
					return false;
				}
				RE::Effect effect;
				effect.baseEffect = base;
				effect.effectItem.magnitude = *mag;
				effect.effectItem.area = *area;
				effect.effectItem.duration = *dur;
				a_out.push_back(effect);
			}
			return !a_out.empty();
		}

		RE::AlchemyItem* MakePotion(std::string_view a_effects)
		{
			const std::string key(a_effects);
			{
				std::scoped_lock lock(g_lock);
				if (auto it = g_potions.find(key); it != g_potions.end()) {
					return it->second;
				}
			}
			RE::BSTArray<RE::Effect> effects;
			auto*                    manager = RE::BGSCreatedObjectManager::GetSingleton();
			if (!manager || !DecodeEffects(a_effects, effects)) {
				return nullptr;
			}
			RE::BSTSmartPointer<RE::AlchemyItem, RE::BGSCreatedObjectManager::BSTCreatedObjectSmartPointerPolicy> created;
			manager->AddPotion(created, effects);
			auto* potion = created.get();
			if (!potion) {
				return nullptr;
			}
			std::scoped_lock lock(g_lock);
			g_keepAlive.push_back(std::move(created));
			g_potions[key] = potion;
			return potion;
		}

		RE::EnchantmentItem* MakeEnchantment(bool a_weapon, std::string_view a_effects)
		{
			const auto key = std::format("{}{}", a_weapon ? 'w' : 'a', a_effects);
			{
				std::scoped_lock lock(g_lock);
				if (auto it = g_enchantments.find(key); it != g_enchantments.end()) {
					return it->second;
				}
			}
			RE::BSTArray<RE::Effect> effects;
			auto*                    manager = RE::BGSCreatedObjectManager::GetSingleton();
			if (!manager || !DecodeEffects(a_effects, effects)) {
				return nullptr;
			}
			auto* enchantment = a_weapon ? manager->AddWeaponEnchantment(effects) : manager->AddArmorEnchantment(effects);
			if (enchantment) {
				std::scoped_lock lock(g_lock);
				g_enchantments[key] = enchantment;
			}
			return enchantment;
		}

		// Every item that carries a player-made enchantment or poison holds one reference
		// on it in the game's created-object manager. Extras we build ourselves have to take
		// that reference too, or the game deletes the enchantment/poison when some other
		// copy goes away (e.g. the temporary party chest) and the remaining copies point at
		// freed memory - which corrupts saves and crashes menus later.
		void AddEnchantmentRef(RE::EnchantmentItem* a_enchantment)
		{
			auto* manager = RE::BGSCreatedObjectManager::GetSingleton();
			if (!manager || !a_enchantment || !a_enchantment->IsDynamicForm()) {
				return;
			}
			RE::BSSpinLockGuard guard(manager->lock);
			for (auto* list : { &manager->weaponEnchantments, &manager->armorEnchantments }) {
				for (auto& data : *list) {
					if (data.magicItem == a_enchantment) {
						InterlockedIncrement(reinterpret_cast<volatile LONG*>(&data.refCount));
						return;
					}
				}
			}
		}

		void AddPoisonRef(RE::AlchemyItem* a_poison)
		{
			auto* manager = RE::BGSCreatedObjectManager::GetSingleton();
			if (manager && a_poison && a_poison->IsDynamicForm()) {
				manager->IncrementRef(a_poison);
			}
		}

		bool HasRelevantExtras(RE::ExtraDataList* a_list)
		{
			using T = RE::ExtraDataType;
			return a_list && (a_list->HasType(T::kEnchantment) || a_list->HasType(T::kHealth) || a_list->HasType(T::kCharge) ||
								 a_list->HasType(T::kTextDisplayData) || a_list->HasType(T::kPoison));
		}

		struct Parsed
		{
			std::string_view                                 base;    // "<plugin>|<hex>" or "*|potion"
			std::vector<std::pair<char, std::string_view>> fields;  // (letter, value)
		};

		Parsed Parse(std::string_view a_key)
		{
			Parsed     out;
			const auto parts = Split(a_key, '#');
			out.base = parts[0];
			for (std::size_t i = 1; i < parts.size(); ++i) {
				if (parts[i].size() >= 2 && parts[i][1] == '=') {
					out.fields.emplace_back(parts[i][0], parts[i].substr(2));
				}
			}
			return out;
		}
	}

	std::string Encode(RE::TESBoundObject* a_base, RE::ExtraDataList* a_extras)
	{
		if (!a_base) {
			return {};
		}
		std::string out;
		if (auto key = FormKey::From(a_base)) {
			out = key->ToString();
		} else if (auto* potion = a_base->As<RE::AlchemyItem>()) {
			const auto effects = EncodeEffects(potion);
			if (effects.empty()) {
				return {};
			}
			out = "*|potion#P=" + effects;
		} else {
			return {};  // some other runtime-created item type
		}

		if (!a_extras || !HasRelevantExtras(a_extras)) {
			return out;
		}
		if (auto* health = a_extras->GetByType<RE::ExtraHealth>()) {
			out += std::format("#h={:g}", health->health);
		}
		if (auto* charge = a_extras->GetByType<RE::ExtraCharge>()) {
			out += std::format("#c={:.0f}", charge->charge);
		}
		if (auto* text = a_extras->GetByType<RE::ExtraTextDisplayData>(); text && !text->displayName.empty()) {
			out += "#n=" + Escape(text->displayName.c_str());
		}
		if (auto* ench = a_extras->GetByType<RE::ExtraEnchantment>(); ench && ench->enchantment) {
			if (const auto ref = FormRef(ench->enchantment); !ref.empty()) {
				out += std::format("#e=k/{}/{}/{}", ref, ench->charge, ench->removeOnUnequip ? 1 : 0);
			} else {
				const auto effects = EncodeEffects(ench->enchantment);
				if (effects.empty()) {
					return {};
				}
				out += std::format("#e={}/{}/{}/{}", a_base->Is(RE::FormType::Weapon) ? 'w' : 'a', ench->charge, ench->removeOnUnequip ? 1 : 0, effects);
			}
		}
		if (auto* poison = a_extras->GetByType<RE::ExtraPoison>(); poison && poison->poison) {
			if (const auto ref = FormRef(poison->poison); !ref.empty()) {
				out += std::format("#x=k/{}/{}", ref, poison->count);
			} else {
				const auto effects = EncodeEffects(poison->poison);
				if (effects.empty()) {
					return {};
				}
				out += std::format("#x=p/{}/{}", poison->count, effects);
			}
		}
		return out;
	}

	RE::TESBoundObject* DecodeBase(std::string_view a_key)
	{
		const auto parsed = Parse(a_key);
		if (parsed.base == "*|potion") {
			for (const auto& [letter, value] : parsed.fields) {
				if (letter == 'P') {
					return MakePotion(value);
				}
			}
			return nullptr;
		}
		const auto bar = parsed.base.find('|');
		if (bar == std::string_view::npos) {
			return nullptr;
		}
		auto key = FormKey::Parse(parsed.base.substr(0, bar), parsed.base.substr(bar + 1));
		return key ? key->Resolve<RE::TESBoundObject>() : nullptr;
	}

	std::string Canonical(std::string_view a_key)
	{
		// Same item, same text: re-derive the "plugin|id" part from the form it resolves to,
		// so keys written by older versions (or with different capitalisation) match the
		// keys this game produces when it scans a container. Extras after '#' are kept.
		const auto hash = a_key.find('#');
		const auto base = a_key.substr(0, hash);
		if (base == "*|potion") {
			return std::string(a_key);
		}
		const auto bar = base.find('|');
		if (bar == std::string_view::npos) {
			return std::string(a_key);
		}
		auto key = FormKey::Parse(base.substr(0, bar), base.substr(bar + 1));
		auto* form = key ? key->ResolveForm() : nullptr;
		auto canonical = form ? FormKey::From(form) : std::nullopt;
		if (!canonical) {
			return std::string(a_key);  // not loaded here: keep it exactly as the others sent it
		}
		auto out = canonical->ToString();
		if (hash != std::string_view::npos) {
			out += a_key.substr(hash);
		}
		return out;
	}

	bool HasExtras(std::string_view a_key)
	{
		for (const auto& [letter, value] : Parse(a_key).fields) {
			if (letter != 'P') {
				return true;
			}
		}
		return false;
	}

	void ApplyExtras(std::string_view a_key, RE::TESBoundObject* a_base, RE::ExtraDataList& a_list)
	{
		for (const auto& [letter, value] : Parse(a_key).fields) {
			switch (letter) {
			case 'h':
				if (auto v = Number<float>(value)) {
					a_list.Add(new RE::ExtraHealth(*v));
				}
				break;
			case 'c':
				if (auto v = Number<float>(value)) {
					auto* charge = new RE::ExtraCharge();
					charge->charge = *v;
					a_list.Add(charge);
				}
				break;
			case 'n':
				a_list.Add(new RE::ExtraTextDisplayData(Unescape(value).c_str()));
				break;
			case 'e':
				{
					// k/<plugin>/<hex>/<max>/<rm>  or  w|a/<max>/<rm>/<effects>
					const auto           parts = Split(value, '/');
					RE::EnchantmentItem* enchantment = nullptr;
					std::uint16_t        max = 0;
					bool                 removeOnUnequip = false;
					if (parts.size() >= 5 && parts[0] == "k") {
						enchantment = ResolveRef<RE::EnchantmentItem>(parts[1], parts[2]);
						max = Number<std::uint16_t>(parts[3]).value_or(0);
						removeOnUnequip = parts[4] == "1";
					} else if (parts.size() >= 4 && (parts[0] == "w" || parts[0] == "a")) {
						// The effects contain '/' themselves: they're everything after the 3rd '/'.
						const auto p1 = value.find('/');
						const auto p2 = value.find('/', p1 + 1);
						const auto p3 = p2 == std::string_view::npos ? p2 : value.find('/', p2 + 1);
						if (p3 != std::string_view::npos) {
							enchantment = MakeEnchantment(parts[0] == "w", value.substr(p3 + 1));
						}
						max = Number<std::uint16_t>(parts[1]).value_or(0);
						removeOnUnequip = parts[2] == "1";
					}
					if (enchantment) {
						AddEnchantmentRef(enchantment);
						a_list.Add(new RE::ExtraEnchantment(enchantment, max, removeOnUnequip));
					} else {
						SKSE::log::warn("Couldn't recreate an enchantment for {}", FormName(a_base));
					}
				}
				break;
			case 'x':
				{
					// k/<plugin>/<hex>/<count>  or  p/<count>/<effects>
					const auto       parts = Split(value, '/');
					RE::AlchemyItem* poison = nullptr;
					std::int32_t     count = 0;
					if (parts.size() >= 4 && parts[0] == "k") {
						poison = ResolveRef<RE::AlchemyItem>(parts[1], parts[2]);
						count = Number<std::int32_t>(parts[3]).value_or(1);
					} else if (parts.size() >= 3 && parts[0] == "p") {
						count = Number<std::int32_t>(parts[1]).value_or(1);
						const auto second = value.find('/', 2);
						if (second != std::string_view::npos) {
							poison = MakePotion(value.substr(second + 1));
						}
					}
					if (poison) {
						AddPoisonRef(poison);
						a_list.Add(new RE::ExtraPoison(poison, count));
					}
				}
				break;
			default:
				break;
			}
		}
	}

	std::string DisplayName(std::string_view a_key)
	{
		for (const auto& [letter, value] : Parse(a_key).fields) {
			if (letter == 'n') {
				return Unescape(value);
			}
		}
		return FormName(DecodeBase(a_key));
	}

	bool IsReadable(const void* a_ptr, std::size_t a_size) noexcept
	{
		const auto addr = reinterpret_cast<std::uintptr_t>(a_ptr);
		if (addr < 0x10000 || (addr & 0x7) != 0) {
			return false;
		}
		MEMORY_BASIC_INFORMATION info{};
		if (VirtualQuery(a_ptr, &info, sizeof(info)) != sizeof(info) || info.State != MEM_COMMIT ||
			(info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
			return false;
		}
		const auto end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
		return addr + a_size <= end;
	}

	bool IsLiveItem(const RE::TESBoundObject* a_item) noexcept
	{
		if (!IsReadable(a_item, sizeof(RE::TESForm))) {
			return false;
		}
		// Only kinds of form that can sit in an inventory (checked without virtual calls).
		using T = RE::FormType;
		switch (a_item->GetFormType()) {
		case T::Armor:
		case T::Weapon:
		case T::Ammo:
		case T::Book:
		case T::Misc:
		case T::Ingredient:
		case T::AlchemyItem:
		case T::Scroll:
		case T::SoulGem:
		case T::KeyMaster:
		case T::Light:
		case T::Apparatus:
		case T::Note:
			return true;
		default:
			return false;
		}
	}

	std::map<RE::TESBoundObject*, std::pair<std::int32_t, std::vector<RE::ExtraDataList*>>> Entries(RE::TESObjectREFR* a_container)
	{
		// Only the reference's own inventory changes. The party chest's base container
		// is created at runtime and always empty, so there's nothing to read there, and
		// every pointer is checked before it's followed.
		std::map<RE::TESBoundObject*, std::pair<std::int32_t, std::vector<RE::ExtraDataList*>>> out;
		auto* changes = a_container ? a_container->GetInventoryChanges() : nullptr;
		if (!changes || !IsReadable(changes, sizeof(RE::InventoryChanges)) || !changes->entryList) {
			return out;
		}
		for (auto* entry : *changes->entryList) {
			if (!entry || !IsReadable(entry, sizeof(RE::InventoryEntryData))) {
				continue;
			}
			auto* item = entry->object;
			if (!IsLiveItem(item) || entry->countDelta <= 0) {
				if (item || entry->countDelta > 0) {
					SKSE::log::warn("Skipped a damaged entry in a container");
				}
				continue;
			}
			auto& slot = out[item];
			slot.first += entry->countDelta;
			if (entry->extraLists && IsReadable(entry->extraLists, sizeof(*entry->extraLists))) {
				for (auto* list : *entry->extraLists) {
					if (list && IsReadable(list, sizeof(RE::ExtraDataList))) {
						slot.second.push_back(list);
					}
				}
			}
		}
		return out;
	}

	std::map<std::string, std::int32_t> Snapshot(RE::TESObjectREFR* a_container)
	{
		std::map<std::string, std::int32_t> result;
		for (auto& [item, data] : Entries(a_container)) {
			auto& [count, lists] = data;
			std::int32_t plain = count;
			for (auto* list : lists) {
				if (!HasRelevantExtras(list)) {
					continue;
				}
				const auto n = std::max(1, list->GetCount());
				plain -= n;
				if (auto key = Encode(item, list); !key.empty()) {
					result[key] += n;
				}
			}
			if (plain > 0) {
				if (auto key = Encode(item, nullptr); !key.empty()) {
					result[key] += plain;
				}
			}
		}
		return result;
	}

	void Reset()
	{
		// After a load the game has rebuilt its player-made potions and enchantments, so
		// our cached pointers to the old ones are stale. The potion handles must not be
		// released either (that would touch the old, freed potions), so they're parked.
		std::scoped_lock lock(g_lock);
		g_potions.clear();
		g_enchantments.clear();
		if (!g_keepAlive.empty()) {
			static auto* parked = new std::vector<decltype(g_keepAlive)>();
			parked->push_back(std::move(g_keepAlive));
			g_keepAlive.clear();
		}
	}

	// The game's ExtraDataList is 0x20 bytes on 1.6.629+ (incl. 1.7.104). If this ever differs,
	// every "new RE::ExtraDataList()" overruns its allocation, so refuse to build at all.
	static_assert(sizeof(RE::ExtraDataList) == 0x20, "ExtraDataList has the wrong size for Anniversary-layout Skyrim");

	bool AddTo(RE::TESObjectREFR* a_container, std::string_view a_key, std::int32_t a_count)
	{
		auto* base = DecodeBase(a_key);
		if (!a_container || !base || a_count <= 0) {
			return false;
		}
		if (!HasExtras(a_key)) {
			a_container->AddObjectToContainer(base, nullptr, a_count, nullptr);
			return true;
		}
		for (std::int32_t i = 0; i < a_count; ++i) {
			auto* extras = new RE::ExtraDataList();
			ApplyExtras(a_key, base, *extras);
			a_container->AddObjectToContainer(base, extras, 1, nullptr);
		}
		return true;
	}

	std::int32_t RemoveFrom(RE::TESObjectREFR* a_container, std::string_view a_key, std::int32_t a_count, RE::TESObjectREFR* a_target)
	{
		auto* base = DecodeBase(a_key);
		if (!a_container || !base || a_count <= 0) {
			return 0;
		}
		const auto reason = a_target ? RE::ITEM_REMOVE_REASON::kStoreInContainer : RE::ITEM_REMOVE_REASON::kRemove;
		const bool plainKey = !HasExtras(a_key);

		std::int32_t                                               removed = 0;
		std::vector<std::pair<RE::ExtraDataList*, std::int32_t>> matches;
		std::int32_t                                               plainAvailable = 0;
		for (auto& [item, data] : a_container->GetInventory([base](RE::TESBoundObject& a_obj) { return &a_obj == base; })) {
			auto& [count, entry] = data;
			plainAvailable = count;
			if (entry && entry->extraLists) {
				for (auto* list : *entry->extraLists) {
					if (!HasRelevantExtras(list)) {
						continue;
					}
					const auto n = std::max(1, list->GetCount());
					plainAvailable -= n;
					if (!plainKey && Encode(item, list) == a_key) {
						matches.emplace_back(list, n);
					}
				}
			}
		}
		if (plainKey) {
			const auto n = std::min(a_count, plainAvailable);
			if (n > 0) {
				a_container->RemoveItem(base, n, reason, nullptr, a_target);
				removed = n;
			}
			return removed;
		}
		for (auto& [list, n] : matches) {
			const auto take = std::min(a_count - removed, n);
			if (take <= 0) {
				break;
			}
			a_container->RemoveItem(base, take, reason, list, a_target);
			removed += take;
		}
		return removed;
	}
}
