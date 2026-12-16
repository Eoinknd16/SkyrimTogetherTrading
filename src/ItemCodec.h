#pragma once

// Turns any item, including improved, renamed, poisoned, player-enchanted items and
// player-made potions, into a text key that another game can turn back into the same
// item.
//
//   <plugin>|<hex>[#field...]     an item from a plugin, plus any one-off extras
//   *|potion#P=<effects>[...]     a potion or poison someone brewed
//
// Fields (always in this order, so identical items give identical keys):
//   h=<health>    improvement level (grindstone / workbench)
//   c=<charge>    current enchantment charge
//   n=<name>      custom name
//   e=<ench>      enchantment: k/<plugin>/<hex>/<max>/<rm>  (from a plugin)
//                              w|a/<max>/<rm>/<effects>    (player-made, weapon|armor)
//   x=<poison>    applied poison: k/<plugin>/<hex>/<count> or p/<count>/<effects>
//   P=<effects>   the effects of a player-made potion or poison
// <effects> = <plugin>/<hex>,<magnitude>,<area>,<duration>;...
// Text that could clash with these separators is %-escaped.
namespace TT::ItemCodec
{
	// Empty if the item can't be described (should be rare).
	std::string Encode(RE::TESBoundObject* a_base, RE::ExtraDataList* a_extras);

	// The base item for a key, creating the potion if it's a player-made one.
	RE::TESBoundObject* DecodeBase(std::string_view a_key);

	// Adds the key's extras (enchantment, improvement, name, poison...) to a list.
	void ApplyExtras(std::string_view a_key, RE::TESBoundObject* a_base, RE::ExtraDataList& a_list);

	// True if the key carries extras, i.e. it can't be stacked with plain copies.
	// The key in the exact form this game writes it (fixes old/odd spellings of the same item).
	std::string Canonical(std::string_view a_key);

	bool HasExtras(std::string_view a_key);

	// Display name for messages ("Ebony Sword", or its custom name).
	std::string DisplayName(std::string_view a_key);

	// Every item in a container, counted per key.
	std::map<std::string, std::int32_t> Snapshot(RE::TESObjectREFR* a_container);

	// The container's own items (base container ignored), with damaged entries skipped.
	std::map<RE::TESBoundObject*, std::pair<std::int32_t, std::vector<RE::ExtraDataList*>>> Entries(RE::TESObjectREFR* a_container);

	// True if a pointer is a real, loaded item (safe to read).
	bool IsLiveItem(const RE::TESBoundObject* a_item) noexcept;

	// Forget cached player-made potions/enchantments (call when a save is loaded).
	void Reset();

	// Adds a_count of the item described by a_key to a container. Returns false if
	// the item couldn't be recreated here.
	bool AddTo(RE::TESObjectREFR* a_container, std::string_view a_key, std::int32_t a_count);

	// Removes up to a_count of exactly this item (matching extras) from a container,
	// optionally moving it into a_target. Returns how many were removed.
	std::int32_t RemoveFrom(RE::TESObjectREFR* a_container, std::string_view a_key, std::int32_t a_count, RE::TESObjectREFR* a_target = nullptr);
}
