# TogetherTrade

An SKSE plugin for **Skyrim Together Reborn** that lets players in a party give and swap items, by parcel.

- **Send to a player.** Look at a party member and press **F6**. A "Send" chest opens: put in what you want to give them and close it. Then choose **Send as a gift** or **Offer in exchange**.
- **Send to someone who isn't nearby.** Press F6 without looking at anyone and pick **Send to a player** from the list.
- **Receive.** You get a message like "Bob sent you Ebony Sword and 2 more. Press F6 to open it." Press F6 and pick **Parcels for you**. You can **take all**, **look through** it and take what you want, or **send it back**. Anything you leave when looking through can go back to the sender or into your **Trade inbox** chest.
- **Exchanges.** If someone offers you items in exchange, you see what they're offering but can't take it yet. Make a **counter-offer** (put in what you'll give them) or **decline**. The player who made the offer then accepts or declines your counter-offer. Only when they accept do both sides get the other's items. Either side can call it off before then, and everything goes back where it came from.
- **Every item is tradeable.** Improved, renamed, poisoned and player-enchanted items keep what makes them unique, and potions you brewed are rebuilt with the same effects. Items from mods work as long as everyone has the mod (Skyrim Together requires that anyway). Quest items can't be traded.
- **Works when you're apart.** If the other player is offline or in a loading screen, the parcel waits in your save and is delivered the next time you're both online. If someone stays away, F6 > **Not delivered yet** lets you take a parcel back.

> **Status: new.** Built for a private group. Back up your saves.

## How it stays safe

- **An item is only ever in one place.** When you send something it leaves your game and waits in your save until the other player's game confirms it arrived. Only then is your copy deleted.
- **Lost messages are sent again, and never applied twice.** Every parcel has an ID that the receiving game remembers.
- **Nothing is shared between games.** Each player has their own outbox and inbox in their own save, so two games can't change the same thing at once.
- **One player decides each exchange.** The player who made the offer accepts, declines or cancels; the other side can only ask. So both games always agree on how an exchange ended.

## Requirements (everyone who trades)

| | Version |
|---|---|
| Skyrim Special Edition (Steam) | 1.7.104 (1.6.629 or later) |
| SKSE64 | 2.3.x for your game version |
| Address Library for SKSE Plugins | for your game version |
| Skyrim Together Reborn | 1.8.4 |
| [STR Plugin Messaging API](https://www.nexusmods.com/skyrimspecialedition/mods/188907) | 0.10.1+ (and its server relay on the Skyrim Together server) |

TogetherTrade doesn't need TogetherSync, and works alongside it.

## Install

1. Download `TogetherTrade.zip` from the [Releases](../../releases) page.
2. Install it with your mod manager like any other mod.
3. Enable `TogetherTrade.esp`. It's ESL-flagged, so it doesn't use a load-order slot. It adds three chests in a room nobody can reach.
4. To use a key other than F6, edit `Data/SKSE/Plugins/TogetherTrade.ini`.

## Known limitations

- Trading goes by Skyrim Together username. If someone changes their username, parcels waiting for their old name can be taken back with F6 > Not delivered yet.
- If a game crashes, or someone loads an older save, right after a trade, that player's side of the trade is undone for them like anything else they did since their last save. Their partner's side isn't, so the item can end up doubled or gone. Save after big trades.
- "Take it back" on an undelivered parcel is only offered when the other player hasn't been online for a couple of minutes, so a parcel can't be taken back while it's arriving.
- Looking at a player to send them something needs them to have TogetherTrade too and to have been online for a few seconds. Otherwise use F6 > Send to a player.

## Logs

`Documents/My Games/Skyrim Special Edition/SKSE/TogetherTrade.log`

## Building

Windows, Visual Studio 2022 (C++ workload), CMake 3.25+, Ninja and vcpkg (`VCPKG_ROOT` set).

```
git clone --recurse-submodules https://github.com/Eoinknd16/SkyrimTogetherTrading
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build
python tools/make_esp.py dist/Data/TogetherTrade.esp
```

The mod is laid out in `dist/Data`. GitHub Actions builds the same zip on every push and attaches it to releases tagged `v*`.

## Credits and license

- [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG)
- [STR Plugin Messaging API](https://www.nexusmods.com/skyrimspecialedition/mods/188907) by caelvanost
- Item encoding and networking shared with [TogetherSync](https://github.com/Eoinknd16/SkyrimTogetherSync)

GPL-3.0-or-later. See [LICENSE](LICENSE).
