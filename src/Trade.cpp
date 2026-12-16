#include "Trade.h"

#include "Ask.h"
#include "FormKey.h"
#include "ItemCodec.h"
#include "Net.h"
#include "Notify.h"
#include "Settings.h"
#include "State.h"

// How trading works
// -----------------
// Everything is a parcel: a list of items (ItemCodec keys) with an ID, sent to one player.
//
//   Gift      items for the other player to take.
//   Return    items sent back (declined, rejected, or a cancelled exchange).
//   Offer     items offered in an exchange. The other player can see them but not take
//             them until the exchange goes through.
//   Counter   the other player's side of an exchange, also locked.
//   Deal      "I accept": the offerer accepts the counter-offer. Both sides unlock.
//   Cancel    the offerer calls the exchange off; the other side sends the offer back.
//   Withdraw  the other side asks to take their counter-offer back.
//
// The player who made the offer decides every exchange (accept, decline, cancel); the
// other side only asks. So the two games can never decide differently at the same time.
//
// An item is only ever in one place. Sending takes the items out of the game and keeps
// the message in our outbox (saved in our save) until the other game confirms it arrived
// (ACK). Until then it's resent every few seconds while we're online, and each message
// has an ID the receiver remembers, so a resend is never applied twice.
//
// Wire format, channel "togethertrade.v1" (to = recipient's Skyrim Together username):
//   M|<id>|<kind>|<ref>|<ref2>|<to>\n<count>\t<item key>\n...
//   A|<id>|<to>          confirmation of M <id>
//   H                    "I'm online" (every 30 s): resend anything waiting for me

namespace TT::Trade
{
	namespace
	{
		constexpr char kChannel[] = "togethertrade.v1";
		constexpr char kPlugin[] = "TogetherTrade.esp";
		constexpr std::uint32_t kRecordType = 'STAT';
		constexpr std::uint32_t kRecordVersion = 1;

		enum class Kind : std::uint8_t
		{
			kGift = 1,
			kReturn = 2,
			kOffer = 3,
			kCounter = 4,
			kDeal = 5,
			kCancel = 6,
			kWithdraw = 7,
			kAccepted = 8  // local only: an exchange that went through, ready to take
		};

		using Items = std::vector<std::pair<std::string, std::int32_t>>;

		struct Parcel
		{
			std::uint64_t id{ 0 };
			std::string   peer;  // who it's to (outgoing) or from (incoming)
			Kind          kind{ Kind::kGift };
			std::uint64_t ref{ 0 };   // Return: parcel being returned. Counter/Deal/Cancel: the offer. Withdraw: the counter.
			std::uint64_t ref2{ 0 };  // Deal: the counter. Offer: the counter-offer made for it, once there is one.
			bool          flag{ false };  // Offer (ours, countered): withdrawal asked for
			Items         items;
		};

		struct Outgoing
		{
			Parcel                                parcel;
			std::chrono::steady_clock::time_point lastSent{};
			std::chrono::steady_clock::time_point created{ std::chrono::steady_clock::now() };
		};

		// All state is used on the game thread only (network messages are handed over
		// with AddTask; SKSE saves and loads on the game thread too).
		std::vector<Outgoing> g_out;         // sent, not yet confirmed
		std::vector<Parcel>   g_inbox;       // for us: gifts/returns/accepted to take, offers and counters to answer
		std::vector<Parcel>   g_myOffers;    // exchanges we offered (items are with the other player, locked)
		std::vector<Parcel>   g_myCounters;  // counter-offers we made (items are with the other player, locked)
		std::deque<std::uint64_t> g_seen;    // IDs of messages already applied

		// ---- our three chests (TogetherTrade.esp, in a room nobody can reach) ----

		enum class Box : std::uint32_t
		{
			kNone = 0,
			kSend = 0x804,    // you put items in to send them
			kParcel = 0x805,  // shows one parcel while you look through it
			kInbox = 0x806    // what you kept from parcels
		};

		Box g_openBox{ Box::kNone };
		// While the send box is open: who to, and whether it's a counter-offer.
		std::string   g_sendTo;
		std::uint64_t g_sendCounterFor{ 0 };
		// While a parcel is being looked through: who it's from.
		std::string g_parcelFrom;

		RE::TESObjectREFR* Chest(Box a_box)
		{
			auto*       handler = RE::TESDataHandler::GetSingleton();
			const auto* plugin = handler ? handler->LookupModByName(kPlugin) : nullptr;
			if (!plugin || plugin->GetCompileIndex() == 0xFF) {
				return nullptr;
			}
			const auto       local = static_cast<RE::FormID>(a_box);
			const auto       index = plugin->GetCompileIndex();
			const RE::FormID id = index == 0xFE ?
			                          0xFE000000 | (static_cast<RE::FormID>(plugin->GetSmallFileCompileIndex()) << 12) | local :
			                          (static_cast<RE::FormID>(index) << 24) | local;
			auto* form = RE::TESForm::LookupByID(id);
			if (auto* ref = form ? form->As<RE::TESObjectREFR>() : nullptr) {
				return ref;
			}
			return handler->LookupForm<RE::TESObjectREFR>(local, kPlugin);
		}

		// ---- small helpers ----

		// "F6", or the key's scan code if it isn't a function key.
		std::string KeyName()
		{
			const int key = Settings::Get().tradeKey;
			if (key >= 0x3B && key <= 0x44) {
				return std::format("F{}", key - 0x3B + 1);
			}
			if (key == 0x57 || key == 0x58) {
				return std::format("F{}", key == 0x57 ? 11 : 12);
			}
			return "your trade key";
		}

		std::uint64_t NewID()
		{
			static std::mt19937_64 rng{ std::random_device{}() ^
										static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) };
			std::uint64_t id = 0;
			while (id == 0) {
				id = rng();
			}
			return id;
		}

		std::int32_t Total(const Items& a_items)
		{
			std::int32_t n = 0;
			for (const auto& [key, count] : a_items) {
				n += count;
			}
			return n;
		}

		std::string Describe(const Items& a_items, std::size_t a_maxLines = 8)
		{
			std::string out;
			std::size_t shown = 0;
			for (const auto& [key, count] : a_items) {
				if (shown == a_maxLines) {
					out += std::format("\n...and {} more", a_items.size() - shown);
					break;
				}
				if (!out.empty()) {
					out += '\n';
				}
				const auto name = ItemCodec::DisplayName(key);
				out += count > 1 ? std::format("{} x{}", name, count) : name;
				++shown;
			}
			return out.empty() ? "nothing" : out;
		}

		// One line, for notifications.
		std::string Summary(const Items& a_items)
		{
			if (a_items.empty()) {
				return "nothing";
			}
			const auto& [key, count] = a_items.front();
			auto first = ItemCodec::DisplayName(key);
			if (count > 1) {
				first = std::format("{} x{}", first, count);
			}
			return a_items.size() == 1 ? first : std::format("{} and {} more", first, a_items.size() - 1);
		}

		Items ToItems(const std::map<std::string, std::int32_t>& a_map)
		{
			Items items;
			for (const auto& [key, count] : a_map) {
				if (count > 0 && !key.empty()) {
					items.emplace_back(key, count);
				}
			}
			return items;
		}

		template <class C>
		auto FindID(C& a_list, std::uint64_t a_id)
		{
			return std::ranges::find_if(a_list, [a_id](const auto& a_entry) {
				if constexpr (std::is_same_v<std::decay_t<decltype(a_entry)>, Outgoing>) {
					return a_entry.parcel.id == a_id;
				} else {
					return a_entry.id == a_id;
				}
			});
		}

		bool Seen(std::uint64_t a_id)
		{
			return std::ranges::find(g_seen, a_id) != g_seen.end();
		}

		void MarkSeen(std::uint64_t a_id)
		{
			g_seen.push_back(a_id);
			while (g_seen.size() > 2000) {
				g_seen.pop_front();
			}
		}

		// Moves every stack (including improved/enchanted ones) from one container to another.
		// If a_onlyQuestItems, only quest items move.
		std::int32_t MoveAll(RE::TESObjectREFR* a_from, RE::TESObjectREFR* a_to, bool a_onlyQuestItems = false)
		{
			if (!a_from || !a_to) {
				return 0;
			}
			std::int32_t moved = 0;
			for (auto& [item, data] : a_from->GetInventory()) {
				auto& [count, entry] = data;
				if (count <= 0 || !ItemCodec::IsLiveItem(item)) {
					continue;
				}
				if (a_onlyQuestItems && !(entry && entry->IsQuestObject())) {
					continue;
				}
				std::int32_t plain = count;
				if (entry && entry->extraLists) {
					std::vector<std::pair<RE::ExtraDataList*, std::int32_t>> lists;
					for (auto* list : *entry->extraLists) {
						if (list) {
							lists.emplace_back(list, std::max(1, list->GetCount()));
						}
					}
					for (auto& [list, n] : lists) {
						const auto take = std::min(n, plain);
						if (take <= 0) {
							break;
						}
						a_from->RemoveItem(item, take, RE::ITEM_REMOVE_REASON::kStoreInContainer, list, a_to);
						plain -= take;
						moved += take;
					}
				}
				if (plain > 0) {
					a_from->RemoveItem(item, plain, RE::ITEM_REMOVE_REASON::kStoreInContainer, nullptr, a_to);
					moved += plain;
				}
			}
			return moved;
		}

		void Activate(Box a_box)
		{
			auto* chest = Chest(a_box);
			if (!chest) {
				Notify("Trade: TogetherTrade.esp isn't enabled");
				g_openBox = Box::kNone;
				return;
			}
			g_openBox = a_box;
			SKSE::GetTaskInterface()->AddTask([handle = chest->CreateRefHandle()]() {
				auto  ref = handle.get();
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (ref && player) {
					ref->ActivateRef(player, 0, nullptr, 0, false);
				}
			});
		}

		// Items that couldn't be recreated in this game go back where they came from.
		Items GiveTo(RE::TESObjectREFR* a_target, const Items& a_items)
		{
			Items failed;
			for (const auto& [key, count] : a_items) {
				if (!ItemCodec::AddTo(a_target, key, count)) {
					SKSE::log::warn("Couldn't recreate {} here", key);
					failed.emplace_back(key, count);
				}
			}
			return failed;
		}

		// ---- network ----

		std::string Wire(const Parcel& a_parcel)
		{
			auto out = std::format("M|{}|{}|{}|{}|{}", a_parcel.id, static_cast<int>(a_parcel.kind), a_parcel.ref, a_parcel.ref2, a_parcel.peer);
			for (const auto& [key, count] : a_parcel.items) {
				out += std::format("\n{}\t{}", count, key);
			}
			return out;
		}

		void Transmit(Outgoing& a_out)
		{
			a_out.lastSent = std::chrono::steady_clock::now();
			Net::Broadcast(kChannel, Wire(a_out.parcel));
		}

		// Queues a message (with or without items) and sends it now if we can.
		void SendOut(Parcel a_parcel)
		{
			if (a_parcel.id == 0) {
				a_parcel.id = NewID();
			}
			SKSE::log::info("Sending {} #{:X} to {} ({} item(s))", static_cast<int>(a_parcel.kind), a_parcel.id, a_parcel.peer, Total(a_parcel.items));
			g_out.push_back({ std::move(a_parcel) });
			Transmit(g_out.back());
		}

		void SendReturn(const std::string& a_to, Items a_items, std::uint64_t a_ref)
		{
			if (a_items.empty()) {
				return;
			}
			Parcel p;
			p.peer = a_to;
			p.kind = Kind::kReturn;
			p.ref = a_ref;
			p.items = std::move(a_items);
			SendOut(std::move(p));
		}

		void SendControl(const std::string& a_to, Kind a_kind, std::uint64_t a_ref, std::uint64_t a_ref2 = 0)
		{
			Parcel p;
			p.peer = a_to;
			p.kind = a_kind;
			p.ref = a_ref;
			p.ref2 = a_ref2;
			SendOut(std::move(p));
		}

		void SendAck(std::uint64_t a_id, const std::string& a_to)
		{
			Net::Broadcast(kChannel, std::format("A|{}|{}", a_id, a_to));
		}

		// The offerer's decisions (also used when a withdrawal or a late counter comes in).
		void DeclineCounter(std::vector<Parcel>::iterator a_counter)
		{
			const auto counter = *a_counter;
			g_inbox.erase(a_counter);
			SendReturn(counter.peer, counter.items, counter.id);
			SendControl(counter.peer, Kind::kCancel, counter.ref);
			if (auto offer = FindID(g_myOffers, counter.ref); offer != g_myOffers.end()) {
				g_myOffers.erase(offer);
			}
		}

		void AcceptCounter(std::vector<Parcel>::iterator a_counter)
		{
			a_counter->kind = Kind::kAccepted;
			const auto peer = a_counter->peer;
			const auto offerID = a_counter->ref;
			const auto counterID = a_counter->id;
			SendControl(peer, Kind::kDeal, offerID, counterID);
			if (auto offer = FindID(g_myOffers, offerID); offer != g_myOffers.end()) {
				g_myOffers.erase(offer);
			}
		}

		void Apply(Parcel&& a_msg)
		{
			const auto from = DisplayName(a_msg.peer);
			switch (a_msg.kind) {
			case Kind::kGift:
				Notify(std::format("{} sent you {}. Press {} to open it.", from, Summary(a_msg.items), KeyName()));
				g_inbox.push_back(std::move(a_msg));
				break;
			case Kind::kReturn:
				if (auto offer = FindID(g_myOffers, a_msg.ref); offer != g_myOffers.end()) {
					g_myOffers.erase(offer);  // they declined our exchange
				}
				if (auto counter = FindID(g_myCounters, a_msg.ref); counter != g_myCounters.end()) {
					g_myCounters.erase(counter);  // they declined our counter-offer
				}
				for (auto& p : g_inbox) {
					if (p.kind == Kind::kOffer && p.ref2 == a_msg.ref) {
						p.ref2 = 0;
						p.flag = false;
					}
				}
				Notify(std::format("{} sent back {}. Press {} to collect it.", from, Summary(a_msg.items), KeyName()));
				g_inbox.push_back(std::move(a_msg));
				break;
			case Kind::kOffer:
				Notify(std::format("{} offers {} in an exchange. Press {} to answer.", from, Summary(a_msg.items), KeyName()));
				g_inbox.push_back(std::move(a_msg));
				break;
			case Kind::kCounter:
				if (auto offer = FindID(g_myOffers, a_msg.ref); offer != g_myOffers.end() && offer->ref2 == 0) {
					offer->ref2 = a_msg.id;
					Notify(std::format("{} offers {} for your exchange. Press {} to answer.", from, Summary(a_msg.items), KeyName()));
					g_inbox.push_back(std::move(a_msg));
				} else {
					// We'd already called that exchange off (or it has an answer): send it straight back.
					SendReturn(a_msg.peer, std::move(a_msg.items), a_msg.id);
				}
				break;
			case Kind::kDeal:
				if (auto offer = FindID(g_inbox, a_msg.ref); offer != g_inbox.end() && offer->kind == Kind::kOffer) {
					offer->kind = Kind::kAccepted;
					offer->ref2 = 0;
					Notify(std::format("{} accepted the exchange. Press {} to collect {}.", from, KeyName(), Summary(offer->items)));
				}
				if (auto counter = FindID(g_myCounters, a_msg.ref2); counter != g_myCounters.end()) {
					g_myCounters.erase(counter);
				}
				break;
			case Kind::kCancel:
				if (auto offer = FindID(g_inbox, a_msg.ref); offer != g_inbox.end() && offer->kind == Kind::kOffer) {
					auto items = offer->items;
					g_inbox.erase(offer);
					SendReturn(a_msg.peer, std::move(items), a_msg.ref);
					Notify(std::format("{} called off the exchange; their items went back to them.", from));
				}
				std::erase_if(g_myCounters, [&](const Parcel& p) { return p.ref == a_msg.ref; });
				break;
			case Kind::kWithdraw:
				if (auto counter = FindID(g_inbox, a_msg.ref); counter != g_inbox.end() && counter->kind == Kind::kCounter) {
					DeclineCounter(counter);
					Notify(std::format("{} took back their counter-offer; the exchange is off and your items are on their way back.", from));
				}
				break;
			default:
				break;
			}
		}

		std::optional<Parcel> ParseMessage(std::string_view a_payload)
		{
			const auto newline = a_payload.find('\n');
			const auto head = a_payload.substr(0, newline);
			// M|id|kind|ref|ref2|to   (to is the rest of the line)
			std::size_t pos[5]{};
			std::size_t at = 0;
			for (auto& p : pos) {
				p = head.find('|', at);
				if (p == std::string_view::npos) {
					return std::nullopt;
				}
				at = p + 1;
			}
			auto num = [&](std::size_t a_start, std::size_t a_end, std::uint64_t& a_out) {
				return std::from_chars(head.data() + a_start, head.data() + a_end, a_out).ec == std::errc{};
			};
			Parcel        p;
			std::uint64_t kind{};
			if (head.substr(0, pos[0]) != "M" || !num(pos[0] + 1, pos[1], p.id) || !num(pos[1] + 1, pos[2], kind) ||
				!num(pos[2] + 1, pos[3], p.ref) || !num(pos[3] + 1, pos[4], p.ref2) || kind < 1 || kind > 7) {
				return std::nullopt;
			}
			p.kind = static_cast<Kind>(kind);
			p.peer = std::string(head.substr(pos[4] + 1));  // the recipient, for now
			std::size_t start = newline;
			while (start != std::string_view::npos) {
				const auto end = a_payload.find('\n', start + 1);
				const auto line = a_payload.substr(start + 1, end == std::string_view::npos ? std::string_view::npos : end - start - 1);
				start = end;
				const auto   tab = line.find('\t');
				std::int32_t count{};
				if (tab == std::string_view::npos ||
					std::from_chars(line.data(), line.data() + tab, count).ec != std::errc{} || count <= 0) {
					continue;
				}
				p.items.emplace_back(ItemCodec::Canonical(line.substr(tab + 1)), count);
			}
			return p;
		}

		void OnMessage(Net::Incoming&& a_in)
		{
			SKSE::GetTaskInterface()->AddTask([in = std::move(a_in)]() {
				if (!State::inGame) {
					return;
				}
				const std::string_view payload = in.payload;
				if (payload == "H") {
					// They're online: resend anything still waiting for them.
					for (auto& out : g_out) {
						if (out.parcel.peer == in.senderName) {
							Transmit(out);
						}
					}
					return;
				}
				if (!Net::OwnNameKnown()) {
					Net::DiscoverOwnName();  // can't tell yet what's for us; it'll be resent
					return;
				}
				const auto me = Net::OwnName();
				if (payload.starts_with("A|")) {
					const auto bar = payload.find('|', 2);
					std::uint64_t id{};
					if (bar == std::string_view::npos || payload.substr(bar + 1) != me ||
						std::from_chars(payload.data() + 2, payload.data() + bar, id).ec != std::errc{}) {
						return;
					}
					if (auto out = FindID(g_out, id); out != g_out.end() && out->parcel.peer == in.senderName) {
						SKSE::log::info("{} received #{:X}", in.senderName, id);
						g_out.erase(out);
					}
					return;
				}
				if (!payload.starts_with("M|")) {
					return;
				}
				auto msg = ParseMessage(payload);
				if (!msg || msg->peer != me || in.senderName.empty()) {
					return;
				}
				msg->peer = in.senderName;  // from now on: who it's from
				const auto id = msg->id;
				if (!Seen(id)) {
					MarkSeen(id);
					SKSE::log::info("Received {} #{:X} from {} ({} item(s))", static_cast<int>(msg->kind), id, in.senderName, Total(msg->items));
					Apply(std::move(*msg));
				}
				SendAck(id, in.senderName);
			});
		}

		// ---- sending ----

		void StartSend(const std::string& a_to, std::uint64_t a_counterFor = 0)
		{
			if (!Net::IsConnected()) {
				Notify("Trade: connect to the Skyrim Together server first");
				return;
			}
			auto* box = Chest(Box::kSend);
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!box || !player) {
				Notify("Trade: TogetherTrade.esp isn't enabled");
				return;
			}
			MoveAll(box, player);  // anything left from last time goes back to you
			g_sendTo = a_to;
			g_sendCounterFor = a_counterFor;
			Notify(a_counterFor ? std::format("Put in what you'll give {} in exchange, then close", a_to) :
			                      std::format("Put in what you want to send to {}, then close", a_to));
			Activate(Box::kSend);
		}

		void FinishSend()
		{
			auto* box = Chest(Box::kSend);
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!box || !player) {
				return;
			}
			if (MoveAll(box, player, true) > 0) {
				Notify("Quest items can't be traded - returned to you");
			}
			auto items = ToItems(ItemCodec::Snapshot(box));
			if (items.empty()) {
				MoveAll(box, player);  // anything that can't be described at all
				return;
			}
			const auto to = g_sendTo;
			const auto counterFor = g_sendCounterFor;

			auto send = [to, counterFor](Kind a_kind) {
				auto* box = Chest(Box::kSend);
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (!box || !player) {
					return;
				}
				Parcel p;
				p.id = NewID();
				p.peer = to;
				p.kind = a_kind;
				p.ref = counterFor;
				for (const auto& [key, count] : ItemCodec::Snapshot(box)) {
					const auto removed = ItemCodec::RemoveFrom(box, key, count);
					if (removed > 0) {
						p.items.emplace_back(key, removed);
					}
				}
				if (MoveAll(box, player) > 0) {
					Notify("Some items couldn't be sent - returned to you");
				}
				if (p.items.empty()) {
					return;
				}
				if (Wire(p).size() > STRPM::kMaxPayloadBytes - 64) {
					for (const auto& [key, count] : p.items) {
						ItemCodec::AddTo(player, key, count);
					}
					Notify("Trade: too many different items for one parcel - send them in two");
					return;
				}
				if (a_kind == Kind::kOffer) {
					g_myOffers.push_back(p);
				} else if (a_kind == Kind::kCounter) {
					g_myCounters.push_back(p);
					if (auto offer = FindID(g_inbox, counterFor); offer != g_inbox.end()) {
						offer->ref2 = p.id;
					}
				}
				Notify(std::format("{} {} to {}", a_kind == Kind::kGift ? "Sent" : "Offered", Summary(p.items), to));
				SendOut(std::move(p));
			};
			auto cancel = []() {
				auto* box = Chest(Box::kSend);
				auto* player = RE::PlayerCharacter::GetSingleton();
				MoveAll(box, player);
			};

			if (counterFor) {
				auto offer = FindID(g_inbox, counterFor);
				if (offer == g_inbox.end() || offer->kind != Kind::kOffer || offer->ref2 != 0) {
					Notify("That exchange isn't open any more - items returned to you");
					cancel();
					return;
				}
				Ask(std::format("Offer {} this:\n{}\n\nfor their:\n{}", to, Describe(items), Describe(offer->items)),
					{ "Send counter-offer", "Cancel" },
					[send, cancel](std::size_t a_button) { a_button == 0 ? send(Kind::kCounter) : cancel(); });
			} else {
				Ask(std::format("Send to {}:\n{}", to, Describe(items)),
					{ "Send as a gift", "Offer in exchange", "Cancel" },
					[send, cancel](std::size_t a_button) {
						if (a_button == 0) {
							send(Kind::kGift);
						} else if (a_button == 1) {
							send(Kind::kOffer);
						} else {
							cancel();
						}
					});
			}
		}

		// ---- receiving ----

		void OpenMenu();

		bool Takeable(const Parcel& a_parcel)
		{
			return a_parcel.kind == Kind::kGift || a_parcel.kind == Kind::kReturn || a_parcel.kind == Kind::kAccepted;
		}

		void LookThrough(std::uint64_t a_id)
		{
			auto parcel = FindID(g_inbox, a_id);
			auto* viewer = Chest(Box::kParcel);
			auto* inbox = Chest(Box::kInbox);
			if (parcel == g_inbox.end() || !viewer || !inbox) {
				return;
			}
			MoveAll(viewer, inbox);  // left over from a parcel nobody finished with
			const auto p = *parcel;
			g_inbox.erase(parcel);
			SendReturn(p.peer, GiveTo(viewer, p.items), p.id);
			g_parcelFrom = p.peer;
			Activate(Box::kParcel);
		}

		void FinishLookThrough()
		{
			auto* viewer = Chest(Box::kParcel);
			auto* inbox = Chest(Box::kInbox);
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!viewer || !inbox || !player) {
				return;
			}
			const auto left = ToItems(ItemCodec::Snapshot(viewer));
			if (left.empty()) {
				MoveAll(viewer, player);
				return;
			}
			const auto from = g_parcelFrom;
			Ask(std::format("You left:\n{}", Describe(left)),
				{ "Keep in my trade inbox", from.empty() ? "Send back" : std::format("Send back to {}", from) },
				[from](std::size_t a_button) {
					auto* viewer = Chest(Box::kParcel);
					auto* inbox = Chest(Box::kInbox);
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (!viewer || !inbox || !player) {
						return;
					}
					if (a_button == 1 && !from.empty()) {
						Items back;
						for (const auto& [key, count] : ItemCodec::Snapshot(viewer)) {
							if (const auto n = ItemCodec::RemoveFrom(viewer, key, count); n > 0) {
								back.emplace_back(key, n);
							}
						}
						MoveAll(viewer, player);
						Notify(std::format("Sent {} back to {}", Summary(back), from));
						SendReturn(from, std::move(back), 0);
					} else {
						MoveAll(viewer, inbox);
						Notify(std::format("Kept in your trade inbox ({} > Trade inbox)", KeyName()));
					}
				});
		}

		void ShowParcels()
		{
			auto it = std::ranges::find_if(g_inbox, Takeable);
			if (it == g_inbox.end()) {
				OpenMenu();
				return;
			}
			const auto& p = *it;
			const auto  id = p.id;
			std::string title = p.kind == Kind::kReturn ? std::format("{} sent back:", DisplayName(p.peer)) :
			                    p.kind == Kind::kAccepted ? std::format("From your exchange with {}:", DisplayName(p.peer)) :
			                                                std::format("{} sent you:", DisplayName(p.peer));
			Ask(std::format("{}\n{}", title, Describe(p.items)), { "Take all", "Look through", "Send back", "Later" },
				[id](std::size_t a_button) {
					auto parcel = FindID(g_inbox, id);
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (parcel == g_inbox.end() || !player) {
						return;
					}
					if (a_button == 0) {
						const auto p = *parcel;
						g_inbox.erase(parcel);
						auto failed = GiveTo(player, p.items);
						Notify(std::format("Took {}", Summary(p.items)));
						if (!failed.empty()) {
							Notify(std::format("{} item(s) don't exist in your game - sent back", failed.size()));
							SendReturn(p.peer, std::move(failed), p.id);
						}
						ShowParcels();
					} else if (a_button == 1) {
						LookThrough(id);
					} else if (a_button == 2) {
						const auto p = *parcel;
						g_inbox.erase(parcel);
						Notify(std::format("Sent {} back to {}", Summary(p.items), DisplayName(p.peer)));
						SendReturn(p.peer, p.items, p.id);
						ShowParcels();
					}
				});
		}

		// Exchanges, one at a time: answers needed first, then ones we're waiting on.
		void ShowExchanges(std::size_t a_skip = 0)
		{
			struct Entry
			{
				int           type;  // 0 counter for us to answer, 1 offer to answer, 2 offer we countered, 3 our offer
				std::uint64_t id;
			};
			std::vector<Entry> entries;
			for (const auto& p : g_inbox) {
				if (p.kind == Kind::kCounter) {
					entries.push_back({ 0, p.id });
				}
			}
			for (const auto& p : g_inbox) {
				if (p.kind == Kind::kOffer) {
					entries.push_back({ p.ref2 ? 2 : 1, p.id });
				}
			}
			for (const auto& p : g_myOffers) {
				if (p.ref2 == 0) {
					entries.push_back({ 3, p.id });
				}
			}
			if (entries.empty()) {
				OpenMenu();
				return;
			}
			const auto  index = a_skip % entries.size();
			const auto  entry = entries[index];
			const bool  more = entries.size() > 1;
			const auto  next = [a_skip]() { ShowExchanges(a_skip + 1); };
			auto        withNext = [more](std::vector<std::string> a_buttons) {
                if (more) {
                    a_buttons.insert(a_buttons.end() - 1, "Next exchange");
                }
                return a_buttons;
			};

			switch (entry.type) {
			case 0:
				{
					auto&       counter = *FindID(g_inbox, entry.id);
					const auto  offer = FindID(g_myOffers, counter.ref);
					const Items mine = offer != g_myOffers.end() ? offer->items : Items{};
					Ask(std::format("{} will give you:\n{}\n\nfor your:\n{}", DisplayName(counter.peer), Describe(counter.items), Describe(mine)),
						withNext({ "Accept", "Decline", "Later" }),
						[id = entry.id, more, next](std::size_t a_button) {
							auto counter = FindID(g_inbox, id);
							if (counter == g_inbox.end() || counter->kind != Kind::kCounter) {
								return;
							}
							if (a_button == 0) {
								const auto peer = counter->peer;
								AcceptCounter(counter);
								Notify(std::format("Exchange with {} done. Your items are in Parcels ({}).", peer, KeyName()));
								ShowParcels();
							} else if (a_button == 1) {
								const auto peer = counter->peer;
								DeclineCounter(counter);
								Notify(std::format("Declined. Both sides' items are going back to {}.", peer));
							} else if (more && a_button == 2) {
								next();
							}
						});
					break;
				}
			case 1:
				{
					const auto& offer = *FindID(g_inbox, entry.id);
					Ask(std::format("{} offers:\n{}\n\nand wants something in exchange.", DisplayName(offer.peer), Describe(offer.items)),
						withNext({ "Make a counter-offer", "Decline", "Later" }),
						[id = entry.id, more, next](std::size_t a_button) {
							auto offer = FindID(g_inbox, id);
							if (offer == g_inbox.end() || offer->kind != Kind::kOffer || offer->ref2 != 0) {
								return;
							}
							if (a_button == 0) {
								StartSend(offer->peer, id);
							} else if (a_button == 1) {
								const auto p = *offer;
								g_inbox.erase(offer);
								SendReturn(p.peer, p.items, p.id);
								Notify(std::format("Declined; {}'s items are going back to them.", DisplayName(p.peer)));
							} else if (more && a_button == 2) {
								next();
							}
						});
					break;
				}
			case 2:
				{
					const auto& offer = *FindID(g_inbox, entry.id);
					const auto  counter = FindID(g_myCounters, offer.ref2);
					const Items mine = counter != g_myCounters.end() ? counter->items : Items{};
					if (offer.flag) {
						Ask(std::format("You asked {} to call off this exchange. Waiting for their game to confirm.", DisplayName(offer.peer)),
							withNext({ "OK" }), [more, next](std::size_t a_button) {
								if (more && a_button == 0) {
									next();
								}
							});
						break;
					}
					Ask(std::format("Waiting for {} to answer.\n\nYou offered:\n{}\n\nfor their:\n{}", DisplayName(offer.peer), Describe(mine), Describe(offer.items)),
						withNext({ "Take back my counter-offer", "Later" }),
						[id = entry.id, more, next](std::size_t a_button) {
							auto offer = FindID(g_inbox, id);
							if (offer == g_inbox.end() || offer->kind != Kind::kOffer || offer->ref2 == 0) {
								return;
							}
							if (a_button == 0) {
								// They decide: if they've already accepted, the deal stands.
								offer->flag = true;
								SendControl(offer->peer, Kind::kWithdraw, offer->ref2);
								Notify(std::format("Asked {} to call it off. If they haven't accepted yet, your items come back.", DisplayName(offer->peer)));
							} else if (more && a_button == 1) {
								next();
							}
						});
					break;
				}
			default:
				{
					const auto& offer = *FindID(g_myOffers, entry.id);
					Ask(std::format("Waiting for {} to make a counter-offer for your:\n{}", DisplayName(offer.peer), Describe(offer.items)),
						withNext({ "Call it off", "Later" }),
						[id = entry.id, more, next](std::size_t a_button) {
							auto offer = FindID(g_myOffers, id);
							if (offer == g_myOffers.end() || offer->ref2 != 0) {
								return;
							}
							if (a_button == 0) {
								const auto peer = offer->peer;
								g_myOffers.erase(offer);
								SendControl(peer, Kind::kCancel, id);
								Notify(std::format("Called off. Your items will come back from {}.", DisplayName(peer)));
							} else if (more && a_button == 1) {
								next();
							}
						});
					break;
				}
			}
		}

		std::vector<std::size_t> Undelivered()
		{
			std::vector<std::size_t> list;
			const auto               now = std::chrono::steady_clock::now();
			for (std::size_t i = 0; i < g_out.size(); ++i) {
				const auto& p = g_out[i].parcel;
				if (!p.items.empty() && now - g_out[i].created > std::chrono::minutes(1)) {
					list.push_back(i);
				}
			}
			return list;
		}

		void ShowUndelivered()
		{
			const auto list = Undelivered();
			if (list.empty()) {
				OpenMenu();
				return;
			}
			const auto& out = g_out[list.front()];
			const auto  id = out.parcel.id;
			const auto  peer = out.parcel.peer;
			if (Net::SeenRecently(peer, std::chrono::minutes(2))) {
				Ask(std::format("Not delivered yet to {}:\n{}\n\n{} is online, so it should arrive shortly.", peer, Describe(out.parcel.items), peer),
					{ "OK" }, [](std::size_t) {});
				return;
			}
			Ask(std::format("Not delivered yet to {}:\n{}\n\nIt'll be delivered next time you're both online.", peer, Describe(out.parcel.items)),
				{ "Take it back", "Keep trying" },
				[id](std::size_t a_button) {
					auto  out = FindID(g_out, id);
					auto* player = RE::PlayerCharacter::GetSingleton();
					if (a_button != 0 || out == g_out.end() || !player) {
						return;
					}
					const auto p = out->parcel;
					g_out.erase(out);
					GiveTo(player, p.items);
					if (p.kind == Kind::kOffer) {
						std::erase_if(g_myOffers, [&](const Parcel& o) { return o.id == p.id; });
					} else if (p.kind == Kind::kCounter) {
						std::erase_if(g_myCounters, [&](const Parcel& c) { return c.id == p.id; });
						for (auto& offer : g_inbox) {
							if (offer.kind == Kind::kOffer && offer.ref2 == p.id) {
								offer.ref2 = 0;
							}
						}
					}
					Notify(std::format("Took back {}", Summary(p.items)));
				});
		}

		void PickRecipient()
		{
			auto names = Net::PartyNames(std::chrono::minutes(5));
			if (names.empty()) {
				Notify("Trade: no other players with TogetherTrade online right now");
				return;
			}
			if (names.size() > 8) {
				names.resize(8);
			}
			auto buttons = names;
			buttons.push_back("Cancel");
			Ask("Send to:", buttons, [names](std::size_t a_button) {
				if (a_button < names.size()) {
					StartSend(names[a_button]);
				}
			});
		}

		void OpenMenu()
		{
			const auto parcels = std::ranges::count_if(g_inbox, Takeable);
			const auto exchanges = std::ranges::count_if(g_inbox, [](const Parcel& p) { return p.kind == Kind::kCounter || p.kind == Kind::kOffer; }) +
			                       std::ranges::count_if(g_myOffers, [](const Parcel& p) { return p.ref2 == 0; });
			const auto undelivered = Undelivered().size();

			std::vector<std::string>           buttons;
			std::vector<std::function<void()>> actions;
			if (parcels > 0) {
				buttons.push_back(std::format("Parcels for you ({})", parcels));
				actions.emplace_back([]() { ShowParcels(); });
			}
			if (exchanges > 0) {
				buttons.push_back(std::format("Exchanges ({})", exchanges));
				actions.emplace_back([]() { ShowExchanges(); });
			}
			buttons.push_back("Send to a player");
			actions.emplace_back([]() { PickRecipient(); });
			buttons.push_back("Trade inbox");
			actions.emplace_back([]() { Activate(Box::kInbox); });
			if (undelivered > 0) {
				buttons.push_back(std::format("Not delivered yet ({})", undelivered));
				actions.emplace_back([]() { ShowUndelivered(); });
			}
			buttons.push_back("Close");
			actions.emplace_back([]() {});
			Ask("Trading", buttons, [actions](std::size_t a_button) {
				if (a_button < actions.size()) {
					actions[a_button]();
				}
			});
		}

		void OnHotkey()
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player || !player->GetParentCell() || !player->Is3DLoaded()) {
				return;
			}
			// Looking at a party member: send straight to them.
			if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
				if (auto ref = pick->GetActiveTarget().get()) {
					if (auto* actor = ref->As<RE::Actor>(); actor && actor != player) {
						if (const auto name = Net::NameForActor(actor->GetFormID()); !name.empty()) {
							StartSend(name);
							return;
						}
					}
				}
			}
			OpenMenu();
		}

		// ---- input and menus ----

		class EventSink final :
			public RE::BSTEventSink<RE::InputEvent*>,
			public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			static EventSink* Get()
			{
				static EventSink singleton;
				return &singleton;
			}

			RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_events, RE::BSTEventSource<RE::InputEvent*>*) override
			{
				if (!a_events || !State::inGame) {
					return RE::BSEventNotifyControl::kContinue;
				}
				for (auto* event = *a_events; event; event = event->next) {
					auto* button = event->AsButtonEvent();
					if (!button || button->GetDevice() != RE::INPUT_DEVICE::kKeyboard || !button->IsDown() ||
						button->GetIDCode() != static_cast<std::uint32_t>(Settings::Get().tradeKey)) {
						continue;
					}
					if (!IsBlockedByMenu()) {
						SKSE::GetTaskInterface()->AddTask([]() { OnHotkey(); });
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event && !a_event->opening && a_event->menuName == RE::ContainerMenu::MENU_NAME) {
					SKSE::GetTaskInterface()->AddTask([]() {
						const auto box = g_openBox;
						g_openBox = Box::kNone;
						if (box == Box::kSend) {
							FinishSend();
						} else if (box == Box::kParcel) {
							FinishLookThrough();
						}
					});
				}
				return RE::BSEventNotifyControl::kContinue;
			}

		private:
			EventSink() = default;

			// Skyrim Souls keeps the game running in menus, so check for menus directly.
			static bool IsBlockedByMenu()
			{
				auto* ui = RE::UI::GetSingleton();
				if (!ui || ui->GameIsPaused()) {
					return true;
				}
				static constexpr std::string_view kMenus[] = {
					"Console", "InventoryMenu", "ContainerMenu", "MagicMenu", "MapMenu", "Journal Menu",
					"Dialogue Menu", "BarterMenu", "GiftMenu", "TweenMenu", "Crafting Menu", "Lockpicking Menu",
					"Book Menu", "StatsMenu", "FavoritesMenu", "Sleep/Wait Menu", "LevelUp Menu", "Training Menu",
					"MessageBoxMenu", "Cursor Menu", "CustomMenu", "Loading Menu", "Main Menu"
				};
				return std::ranges::any_of(kMenus, [ui](std::string_view a_menu) { return ui->IsMenuOpen(a_menu); });
			}
		};

		// ---- save game ----

		void WriteParcel(std::string& a_out, char a_section, const Parcel& a_p)
		{
			a_out += std::format("{}|{}|{}|{}|{}|{}|{}\n", a_section, a_p.id, static_cast<int>(a_p.kind), a_p.ref, a_p.ref2, a_p.flag ? 1 : 0, a_p.peer);
			for (const auto& [key, count] : a_p.items) {
				a_out += std::format("{}\t{}\n", count, key);
			}
		}
	}

	void Save(SKSE::SerializationInterface* a_intfc)
	{
		std::string blob;
		for (const auto& out : g_out) {
			WriteParcel(blob, 'O', out.parcel);
		}
		for (const auto& p : g_inbox) {
			WriteParcel(blob, 'I', p);
		}
		for (const auto& p : g_myOffers) {
			WriteParcel(blob, 'F', p);
		}
		for (const auto& p : g_myCounters) {
			WriteParcel(blob, 'C', p);
		}
		for (const auto id : g_seen) {
			blob += std::format("S|{}\n", id);
		}
		if (!a_intfc->OpenRecord(kRecordType, kRecordVersion)) {
			return;
		}
		const auto size = static_cast<std::uint32_t>(blob.size());
		a_intfc->WriteRecordData(size);
		a_intfc->WriteRecordData(blob.data(), size);
	}

	void Load(SKSE::SerializationInterface* a_intfc)
	{
		std::uint32_t type{}, version{}, length{};
		while (a_intfc->GetNextRecordInfo(type, version, length)) {
			if (type != kRecordType || version != kRecordVersion) {
				continue;
			}
			std::uint32_t size{};
			a_intfc->ReadRecordData(size);
			if (size > 64u * 1024 * 1024) {
				return;
			}
			std::string blob(size, '\0');
			a_intfc->ReadRecordData(blob.data(), size);

			Parcel* current = nullptr;
			std::size_t start = 0;
			while (start < blob.size()) {
				auto end = blob.find('\n', start);
				if (end == std::string::npos) {
					end = blob.size();
				}
				const std::string_view line(blob.data() + start, end - start);
				start = end + 1;
				if (line.empty()) {
					continue;
				}
				if (line[0] >= '0' && line[0] <= '9') {  // item line: count \t key
					const auto   tab = line.find('\t');
					std::int32_t count{};
					if (current && tab != std::string_view::npos &&
						std::from_chars(line.data(), line.data() + tab, count).ec == std::errc{} && count > 0) {
						current->items.emplace_back(ItemCodec::Canonical(line.substr(tab + 1)), count);
					}
					continue;
				}
				const auto f = SplitFields(line);
				if (line[0] == 'S' && f.size() == 2) {
					std::uint64_t id{};
					if (std::from_chars(f[1].data(), f[1].data() + f[1].size(), id).ec == std::errc{}) {
						g_seen.push_back(id);
					}
					current = nullptr;
					continue;
				}
				if (f.size() < 7) {
					current = nullptr;
					continue;
				}
				Parcel        p;
				std::uint64_t kind{}, flag{};
				std::from_chars(f[1].data(), f[1].data() + f[1].size(), p.id);
				std::from_chars(f[2].data(), f[2].data() + f[2].size(), kind);
				std::from_chars(f[3].data(), f[3].data() + f[3].size(), p.ref);
				std::from_chars(f[4].data(), f[4].data() + f[4].size(), p.ref2);
				std::from_chars(f[5].data(), f[5].data() + f[5].size(), flag);
				p.kind = static_cast<Kind>(kind);
				p.flag = flag != 0;
				// The name is everything after the sixth '|'.
				std::size_t at = 0;
				for (int i = 0; i < 6; ++i) {
					at = line.find('|', at) + 1;
				}
				p.peer = std::string(line.substr(at));
				switch (line[0]) {
				case 'O':
					g_out.push_back({ std::move(p) });
					current = &g_out.back().parcel;
					break;
				case 'I':
					g_inbox.push_back(std::move(p));
					current = &g_inbox.back();
					break;
				case 'F':
					g_myOffers.push_back(std::move(p));
					current = &g_myOffers.back();
					break;
				case 'C':
					g_myCounters.push_back(std::move(p));
					current = &g_myCounters.back();
					break;
				default:
					current = nullptr;
					break;
				}
			}
			SKSE::log::info("Loaded: {} unconfirmed, {} in inbox, {} offers, {} counter-offers", g_out.size(), g_inbox.size(),
				g_myOffers.size(), g_myCounters.size());
		}
	}

	void Revert()
	{
		g_out.clear();
		g_inbox.clear();
		g_myOffers.clear();
		g_myCounters.clear();
		g_seen.clear();
		g_openBox = Box::kNone;
	}

	void Install()
	{
		Net::RegisterChannel(kChannel, &OnMessage);
		if (auto* input = RE::BSInputDeviceManager::GetSingleton()) {
			input->AddEventSink<RE::InputEvent*>(EventSink::Get());
		}
		if (auto* ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(EventSink::Get());
		}
		SKSE::log::info("Trading installed (hotkey scan code {})", Settings::Get().tradeKey);
	}

	void OnGameReady()
	{
		g_openBox = Box::kNone;
		for (const auto box : { Box::kSend, Box::kParcel, Box::kInbox }) {
			if (!Chest(box)) {
				Notify("TogetherTrade: enable TogetherTrade.esp in your load order");
				break;
			}
		}
		// Anything left in the send box (game closed with it open) goes back to the player.
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			if (MoveAll(Chest(Box::kSend), player) > 0) {
				Notify("Trade: items you were about to send are back in your inventory");
			}
		}
		const auto waiting = std::ranges::count_if(g_inbox, Takeable) +
		                     std::ranges::count_if(g_inbox, [](const Parcel& p) { return p.kind == Kind::kCounter || (p.kind == Kind::kOffer && p.ref2 == 0); });
		if (waiting > 0) {
			Notify(std::format("Trade: {} thing(s) waiting for you. Press {}.", waiting, KeyName()));
		}
	}

	void Tick()
	{
		if (!State::inGame || !Net::TryInit() || !Net::IsConnected()) {
			return;
		}
		const auto  now = std::chrono::steady_clock::now();
		static auto lastWhoAmI = std::chrono::steady_clock::time_point{};
		static auto lastHere = std::chrono::steady_clock::time_point{};
		if (now - lastWhoAmI > (Net::OwnNameKnown() ? std::chrono::seconds(60) : std::chrono::seconds(5))) {
			lastWhoAmI = now;
			Net::DiscoverOwnName();
		}
		if (now - lastHere > std::chrono::seconds(30)) {
			lastHere = now;
			Net::Broadcast(kChannel, "H");
		}
		for (auto& out : g_out) {
			if (now - out.lastSent > std::chrono::seconds(15)) {
				Transmit(out);
			}
		}
	}
}
