/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): weekly per-character memberships sold by Gizzlo Coinwhistle (creature 900080). One engine runs two products: the Coinwhistle Repair Rebate Club (product 1) and Coinwhistle Spirit Express (product 2, called Afterlife Assurance or Assurance in code, conf, and tables; its spirit healer option is in tofu_exchange_assurance.cpp).
 *
 * Membership (both products): joining at Gizzlo takes the week's premium (by the character's level bracket at payment) and starts a 7-day real-time period (the club also gets that bracket's rebate cap). At the deadline the premium is taken again (renewal) and the next period starts at that moment. A deadline that passes while the character is offline (or the product is off) pauses the membership: the next login takes one payment and starts a new period then; missed weeks are neither charged nor counted. Cancel stops renewal without a refund; the period runs out and the membership ends. Every payment, failed renewal, and end sends a mail. Lifetime weeks paid are kept forever.
 * Member Exclusive (each product counts its own weeks): on each payment, with N = weeks paid before it, N% chance of Landro's Pet Box (50301) and N/2% chance of Landro's Gift Box (54218), rolled independently, mailed separately.
 * Rebate: PlayerScript::OnPlayerBeforeDurabilityRepair fires before the core repairs (one item or Repair All) with the final discount and the guild-bank flag, but no cost and no after-repair hook exists. So the module computes each damaged item's cost with the core's own formula (Player::DurabilityRepair) and, on the player's next update, rebates the items now at full durability: the core restores an item only when its charge (own gold or guild bank) succeeded. The rebate is mailed at once, limited by the period's cap; a cap of 0 means no cap.
 * State: acore_characters.tofu_exchange_membership (key guid and product), loaded once at startup into memory and written on every change. Bots never talk to Gizzlo, so they never have a row; their repairs leave after one map lookup.
 * Character GUIDs are reused: at startup the core hands out MAX(characters.guid) + 1, so deleting the newest character and restarting gives its GUID to the next new one. A character's rows are deleted with it (OnPlayerDeleteFromDB, inside the core's delete transaction), and rows of characters that no longer exist (deleted with plain SQL) are purged at startup, before anyone can log in.
 */

#include "tofu_exchange_membership.h"

#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "GossipDef.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "Mail.h"
#include "Player.h"
#include "PlayerScript.h"
#include "Random.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "World.h"
#include "WorldScript.h"
#include "WorldSession.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace TofuExchange::Club
{
    constexpr uint32 NPC_ENTRY = 900080;
    constexpr uint32 TEXT_CLUB = 900077;
    constexpr uint32 TEXT_ASSURANCE = 900081;
    constexpr uint32 WEEK = 7 * 24 * 3600;
    constexpr uint32 ITEM_PET_BOX = 50301;
    constexpr uint32 ITEM_GIFT_BOX = 54218;

    // Products: index 0 = the club (product 1, senders 20 to 29), index 1 = Afterlife Assurance (product 2, senders 30 to 39).
    constexpr uint32 PRODUCTS = 2;
    constexpr uint32 P_CLUB = 0;
    constexpr uint32 P_ASSURANCE = 1;
    constexpr uint32 SENDER_BLOCK = 10;

    // Offsets inside a product's sender block.
    constexpr uint32 OFF_SHOW = 0;                     // status lines and the option on the hub
    constexpr uint32 OFF_JOIN = 1;
    constexpr uint32 OFF_CANCEL = 2;
    constexpr uint32 OFF_RESUME = 3;
    constexpr uint32 OFF_BACK = 4;

    uint8 ProductId(uint32 p) { return uint8(p + 1); }
    uint32 SenderOf(uint32 p, uint32 offset) { return SENDER_FIRST + p * SENDER_BLOCK + offset; }

    struct ProductInfo
    {
        uint32 text;                                   // npc_text of the product page
        char const* hubLabel;
        char const* confName;                          // TofuExchange.<confName>.*
        char const* logName;
        char const* mailPrefix;                        // mail subject prefix
        char const* cancelNoun;                        // what the failed-renewal mail cancels
        char const* fullName;                          // used in the join confirm box
        char const* joinLabel;                         // "<joinLabel> <premium> a week."
        char const* welcome;                           // Gizzlo's whisper on joining
        char const* covered;                           // the payment mail's coverage sentence (the club adds its cap, or "in full" with no cap)
        char const* guarantee;                         // the payment mail's last line before the signature
        bool hasCap;
    };

    ProductInfo const PRODUCT[PRODUCTS] =
    {
        { TEXT_CLUB, "Repair Rebate Club", "Rebate", "rebate club", "Repair Rebate Club", "Repair Rebate Club membership", "the Coinwhistle Repair Rebate Club", "Join the club for", "Welcome to the club, $n! Your repairs are covered for the next 7 days.", "Your repairs are covered for the next 7 days", "Every copper you hand a blacksmith comes straight back to you. That is the Steamwheedle guarantee!", true },
        { TEXT_ASSURANCE, "Coinwhistle Spirit Express", "Assurance", "spirit express", "Spirit Express", "Spirit Express pass", "Coinwhistle Spirit Express", "Buy a pass for", "Welcome aboard, $n! The Cartel has your spirit covered for the next 7 days.", "Should you meet an untimely end in the next 7 days, just tell a spirit healer you're covered.", "Walking is for the living. That is the Coinwhistle guarantee!", false },
    };

    constexpr uint32 BRACKETS = 5;
    uint8 const BRACKET_MAX_LEVEL[BRACKETS] = { 29, 59, 69, 79, 255 };
    char const* const BRACKET_KEY[BRACKETS] = { "1to29", "30to59", "60to69", "70to79", "80" };

    struct ProductConf
    {
        bool enable = false;
        std::array<uint32, BRACKETS> premiumGold = {};
        std::array<uint32, BRACKETS> capGold = {};     // the club only
    };

    struct Conf
    {
        bool exchangeEnable = false;
        std::array<ProductConf, PRODUCTS> product =
        { {
            { false, { 1, 5, 15, 30, 75 }, { 0, 0, 0, 0, 0 } },
            { false, { 10, 30, 80, 150, 250 }, { 0, 0, 0, 0, 0 } },
        } };
    };

    struct PendingRepair
    {
        ObjectGuid item;
        uint32 cost = 0;
    };

    struct Member
    {
        uint32 guid = 0;
        bool autorenew = false;
        uint32 periodEnd = 0;                          // unix time; 0 = not a member now
        uint32 weeksPaid = 0;
        uint32 premium = 0;                            // copper paid for the current period
        uint32 cap = 0;                                // copper of rebates the current period allows; 0 = no cap (the club)
        uint32 rebated = 0;                            // copper rebated in the current period
        std::vector<PendingRepair> pending;            // repairs waiting for the next update
        bool pendingGuildBank = false;
    };

    std::mutex sLock;                                  // guards sConf and sMembers
    Conf sConf;
    std::array<std::unordered_map<uint32, Member>, PRODUCTS> sMembers;   // per product; key: character GUID counter
    std::atomic<uint32> sRows{ 0 };                    // rows of all products together

    void CountRows()                                   // call with sLock held
    {
        uint32 rows = 0;
        for (auto const& members : sMembers)
            rows += uint32(members.size());
        sRows = rows;
    }

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    Conf GetConf()
    {
        std::lock_guard<std::mutex> guard(sLock);
        return sConf;
    }

    bool Enabled(uint32 p)
    {
        Conf conf = GetConf();
        return conf.exchangeEnable && conf.product[p].enable;
    }

    bool GetMember(uint32 p, uint32 guid, Member& out)
    {
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers[p].find(guid);
        if (it == sMembers[p].end())
            return false;
        out = it->second;
        return true;
    }

    // Writes the stored fields back; the pending repair list in memory is left as it is.
    void PutMember(uint32 p, Member const& member)
    {
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers[p].find(member.guid);
        if (it == sMembers[p].end())
        {
            Member stored = member;
            stored.pending.clear();
            sMembers[p].emplace(member.guid, std::move(stored));
            CountRows();
            return;
        }
        Member& stored = it->second;
        stored.autorenew = member.autorenew;
        stored.periodEnd = member.periodEnd;
        stored.weeksPaid = member.weeksPaid;
        stored.premium = member.premium;
        stored.cap = member.cap;
        stored.rebated = member.rebated;
    }

    void SaveRow(CharacterDatabaseTransaction trans, uint32 p, Member const& m)
    {
        trans->Append("REPLACE INTO `tofu_exchange_membership` (`guid`, `product`, `autorenew`, `period_end`, `weeks_paid`, `premium_copper`, `cap_copper`, `rebated_copper`) VALUES ({}, {}, {}, {}, {}, {}, {}, {})", m.guid, ProductId(p), m.autorenew ? 1 : 0, m.periodEnd, m.weeksPaid, m.premium, m.cap, m.rebated);
    }

    uint32 BracketOf(uint8 level)
    {
        for (uint32 i = 0; i < BRACKETS; ++i)
            if (level <= BRACKET_MAX_LEVEL[i])
                return i;
        return BRACKETS - 1;
    }

    std::string Money(uint64 copper)
    {
        uint64 gold = copper / 10000;
        uint64 silver = (copper / 100) % 100;
        uint64 cop = copper % 100;
        std::string out;
        if (gold)
            out += std::to_string(gold) + "g";
        if (silver)
            out += (out.empty() ? "" : " ") + std::to_string(silver) + "s";
        if (cop || out.empty())
            out += (out.empty() ? "" : " ") + std::to_string(cop) + "c";
        return out;
    }

    std::string Remaining(uint32 periodEnd, uint32 now)
    {
        uint32 left = periodEnd > now ? periodEnd - now : 0;
        return std::to_string(left / 86400) + "d " + std::to_string((left % 86400) / 3600) + "h";
    }

    std::string Percent(uint32 halves)
    {
        // halves = percent x 2, so N/2 can show .5
        halves = std::min<uint32>(halves, 200);
        return std::to_string(halves / 2) + (halves % 2 ? ".5" : "") + "%";
    }

    void Whisper(Player* player, Creature* creature, std::string text)
    {
        std::string const token = "$n";
        for (size_t at = text.find(token); at != std::string::npos; at = text.find(token, at))
            text.replace(at, token.size(), player->GetName());
        if (creature)
            creature->Whisper(text, LANG_UNIVERSAL, player);
        else
            ChatHandler(player->GetSession()).SendSysMessage("Gizzlo Coinwhistle whispers: " + text);
    }

    void SendMail(CharacterDatabaseTransaction trans, Player* player, std::string const& subject, std::string const& body, uint32 money, std::vector<uint32> const& items)
    {
        MailDraft draft(subject, body);
        if (money)
            draft.AddMoney(money);
        for (uint32 entry : items)
        {
            if (Item* item = Item::CreateItem(entry, 1, player))
            {
                item->SaveToDB(trans);
                draft.AddItem(item);
            }
        }
        draft.SendMailTo(trans, MailReceiver(player), MailSender(MAIL_CREATURE, NPC_ENTRY), MAIL_CHECK_MASK_NONE, 0);
    }

    // Takes one week's premium. The new period starts now. On a failed renewal the membership ends.
    bool Pay(Player* player, uint32 p, Member& m, bool renewal)
    {
        Conf conf = GetConf();
        ProductInfo const& info = PRODUCT[p];
        uint32 bracket = BracketOf(player->GetLevel());
        uint32 premium = conf.product[p].premiumGold[bracket] * 10000;
        uint32 cap = info.hasCap ? conf.product[p].capGold[bracket] * 10000 : 0;
        std::string name = player->GetName();

        if (!player->HasEnoughMoney(premium))
        {
            if (!renewal)
                return false;
            m.periodEnd = 0;
            m.autorenew = false;
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            SaveRow(trans, p, m);
            SendMail(trans, player, std::string(info.mailPrefix) + ": Membership Canceled", name + ",\n\nI tried to collect your weekly fee of " + Money(premium) + ", and your coin purse came up short. Rules are rules, so your " + info.cancelNoun + " has been canceled.\n\nYour " + std::to_string(m.weeksPaid) + " weeks as a member stay on my books. Stop by any time with the fee and we will pick up right where we left off.\n\nRegretfully (and with interest),\nGizzlo", 0, {});
            CharacterDatabase.CommitTransaction(trans);
            PutMember(p, m);
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): {} renewal failed, fee {}, has {}; membership canceled after {} weeks.", name, m.guid, info.logName, Money(premium), Money(player->GetMoney()), m.weeksPaid);
            return false;
        }

        player->ModifyMoney(-int32(premium));
        uint32 weeksBefore = m.weeksPaid;
        m.weeksPaid = weeksBefore + 1;
        m.periodEnd = Now() + WEEK;
        m.autorenew = true;
        m.premium = premium;
        m.cap = cap;
        m.rebated = 0;

        std::vector<uint32> gifts;
        bool petBox = weeksBefore > 0 && urand(1, 100) <= std::min<uint32>(weeksBefore, 100);
        bool giftBox = weeksBefore > 0 && urand(1, 200) <= std::min<uint32>(weeksBefore, 200);
        if (petBox)
            gifts.push_back(ITEM_PET_BOX);
        if (giftBox)
            gifts.push_back(ITEM_GIFT_BOX);

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveGoldToDB(trans);
        SaveRow(trans, p, m);
        std::string covered = !info.hasCap ? std::string(info.covered) : cap ? std::string(info.covered) + ", up to " + Money(cap) + "." : std::string(info.covered) + ", in full.";
        SendMail(trans, player, std::string(info.mailPrefix) + ": Payment Received", "Greetings, " + name + "!\n\nGizzlo Coinwhistle here, confirming that your weekly membership fee of " + Money(premium) + " has been collected. " + covered + "\n\nWeeks as a member: " + std::to_string(m.weeksPaid) + ".\n\n" + info.guarantee + "\n\nYour friend in finance,\nGizzlo", 0, {});
        if (!gifts.empty())
            SendMail(trans, player, "Member Exclusive: A Gift from Gizzlo", name + ",\n\nAs a thank-you for " + std::to_string(weeksBefore) + " weeks of loyal membership, the Cartel has authorized a Member Exclusive gift, attached. Do not ask where it came from. Booty Bay customs certainly did not.\n\nGizzlo", 0, gifts);
        CharacterDatabase.CommitTransaction(trans);
        PutMember(p, m);

        LOG_INFO("module", "mod-tofu-exchange: {} ({}): {} {} paid {} (level {}, cap {}), week {}, period ends {}; gift roll pet {}% {}, gift {} {}.", name, m.guid, info.logName, renewal ? "renewal" : "join", Money(premium), uint32(player->GetLevel()), info.hasCap && !cap ? std::string("none") : Money(cap), m.weeksPaid, m.periodEnd, std::min<uint32>(weeksBefore, 100), petBox ? "won" : "no", Percent(weeksBefore), giftBox ? "won" : "no");
        return true;
    }

    // Handles a deadline that has passed: one renewal payment, however long ago the deadline was, or the end of a canceled membership.
    void ProcessDeadlines(Player* player, uint32 p)
    {
        if (!Enabled(p))
            return;
        Member m;
        if (!GetMember(p, player->GetGUID().GetCounter(), m))
            return;
        ProductInfo const& info = PRODUCT[p];

        if (!m.periodEnd || m.periodEnd > Now())
            return;
        if (m.autorenew)
        {
            Pay(player, p, m, true);
            return;
        }
        m.periodEnd = 0;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        SaveRow(trans, p, m);
        SendMail(trans, player, std::string(info.mailPrefix) + ": Membership Ended", player->GetName() + ",\n\nYour paid week is up and, as you asked, I did not renew. Your " + std::to_string(m.weeksPaid) + " weeks as a member stay on my books whenever you want back in.\n\nGizzlo", 0, {});
        CharacterDatabase.CommitTransaction(trans);
        PutMember(p, m);
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): {} membership ended (canceled) after {} weeks.", player->GetName(), m.guid, info.logName, m.weeksPaid);
    }

    // The core's repair cost for one item (Player::DurabilityRepair), or 0 when it has no durability lost.
    uint32 RepairCost(Item* item, float discountMod)
    {
        if (!item)
            return 0;
        uint32 maxDurability = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
        uint32 curDurability = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
        if (!maxDurability || curDurability >= maxDurability)
            return 0;
        ItemTemplate const* proto = item->GetTemplate();
        DurabilityCostsEntry const* dcost = sDurabilityCostsStore.LookupEntry(proto->ItemLevel);
        if (!dcost)
            return 0;
        DurabilityQualityEntry const* qualityMod = sDurabilityQualityStore.LookupEntry((proto->Quality + 1) * 2);
        if (!qualityMod)
            return 0;
        uint32 multiplier = dcost->multiplier[ItemSubClassToDurabilityMultiplierId(proto->Class, proto->SubClass)];
        uint32 cost = uint32((maxDurability - curDurability) * multiplier * double(qualityMod->quality_mod));
        cost = uint32(cost * discountMod * sWorld->getRate(RATE_REPAIRCOST));
        return cost ? cost : 1;
    }

    void QueueRepair(Player* player, ObjectGuid itemGuid, float discountMod, bool guildBank)
    {
        if (!sRows.load() || !Enabled(P_CLUB))
            return;
        uint32 guid = player->GetGUID().GetCounter();
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sMembers[P_CLUB].find(guid);
            if (it == sMembers[P_CLUB].end() || it->second.periodEnd <= Now())
                return;
        }

        std::vector<PendingRepair> found;
        auto add = [&](Item* item)
        {
            if (uint32 cost = RepairCost(item, discountMod))
                found.push_back({ item->GetGUID(), cost });
        };
        if (itemGuid)
            add(player->GetItemByGuid(itemGuid));
        else
        {
            // The same slots as Player::DurabilityRepairAll: equipment, backpack, and bags, then the items inside bags.
            for (uint8 i = EQUIPMENT_SLOT_START; i < INVENTORY_SLOT_ITEM_END; ++i)
                add(player->GetItemByPos(INVENTORY_SLOT_BAG_0, i));
            for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
                for (uint8 i = 0; i < MAX_BAG_SIZE; ++i)
                    add(player->GetItemByPos(bag, i));
        }
        if (found.empty())
            return;

        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers[P_CLUB].find(guid);
        if (it == sMembers[P_CLUB].end())
            return;
        it->second.pending.insert(it->second.pending.end(), found.begin(), found.end());
        it->second.pendingGuildBank = guildBank;
    }

    // Rebates the queued repairs whose items are now at full durability (the core charged for them).
    void FlushRepairs(Player* player)
    {
        uint32 guid = player->GetGUID().GetCounter();
        std::vector<PendingRepair> pending;
        bool guildBank = false;
        Member m;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sMembers[P_CLUB].find(guid);
            if (it == sMembers[P_CLUB].end() || it->second.pending.empty())
                return;
            pending = std::move(it->second.pending);
            it->second.pending.clear();
            guildBank = it->second.pendingGuildBank;
            m = it->second;
        }

        uint32 paid = 0;
        for (PendingRepair const& repair : pending)
        {
            Item* item = player->GetItemByGuid(repair.item);
            if (item && item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY) && item->GetUInt32Value(ITEM_FIELD_DURABILITY) == item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY))
                paid += repair.cost;
        }
        if (!paid)
            return;

        bool capped = m.cap != 0;                      // 0 = no cap
        uint32 left = !capped ? paid : m.cap > m.rebated ? m.cap - m.rebated : 0;
        uint32 amount = std::min(paid, left);
        if (!amount)
        {
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): repair of {} ({}) not rebated, this week's cap of {} is used.", player->GetName(), guid, Money(paid), guildBank ? "guild bank" : "own gold", Money(m.cap));
            return;
        }

        m.rebated = amount > std::numeric_limits<uint32>::max() - m.rebated ? std::numeric_limits<uint32>::max() : m.rebated + amount;
        uint32 leftAfter = capped ? m.cap - m.rebated : 0;
        std::string body;
        if (!capped)
            body = "Your repair bill of " + Money(amount) + " is covered, as promised.\n\nGizzlo";
        else
        {
            std::string first = amount == paid ? "Your repair bill of " + Money(amount) + " is covered, as promised." : "Your repair bill was " + Money(paid) + ". I've covered " + Money(amount) + ", which uses up this week's coverage of " + Money(m.cap) + ".";
            body = first + " Coverage left this week: " + Money(leftAfter) + " of " + Money(m.cap) + ".\n\nGizzlo";
        }

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        SaveRow(trans, P_CLUB, m);
        SendMail(trans, player, "Repair Rebate: " + Money(amount), body, amount, {});
        CharacterDatabase.CommitTransaction(trans);
        PutMember(P_CLUB, m);
        if (capped)
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): repair of {} ({}) rebated {}, {} of {} left this week.", player->GetName(), guid, Money(paid), guildBank ? "guild bank" : "own gold", Money(amount), Money(leftAfter), Money(m.cap));
        else
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): repair of {} ({}) rebated {}, no cap.", player->GetName(), guid, Money(paid), guildBank ? "guild bank" : "own gold", Money(amount));
    }

    void ShowPage(Player* player, Creature* creature, uint32 p)
    {
        ClearGossipMenuFor(player);
        Conf conf = GetConf();
        ProductInfo const& info = PRODUCT[p];
        uint32 bracket = BracketOf(player->GetLevel());
        uint32 premium = conf.product[p].premiumGold[bracket] * 10000;
        uint32 cap = conf.product[p].capGold[bracket] * 10000;
        uint32 now = Now();
        uint32 const showSender = SenderOf(p, OFF_SHOW);

        Member m;
        bool known = GetMember(p, player->GetGUID().GetCounter(), m);
        bool active = known && m.periodEnd > now;
        std::string feeLine = !info.hasCap ? "Your fee: " + Money(premium) + " a week." : cap ? "Your fee: " + Money(premium) + " a week, covering up to " + Money(cap) + " in repairs." : "Your fee: " + Money(premium) + " a week, covering all your repairs.";

        if (active)
        {
            uint32 left = m.cap > m.rebated ? m.cap - m.rebated : 0;
            if (m.autorenew)
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: member, renews in " + Remaining(m.periodEnd, now) + " for " + Money(premium) + ".", showSender, 0);
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: canceled, coverage ends in " + Remaining(m.periodEnd, now) + ".", showSender, 0);
            if (info.hasCap && m.cap)
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Coverage left this week: " + Money(left) + " of " + Money(m.cap) + ".", showSender, 0);
            std::string weeks = "Weeks as a member: " + std::to_string(m.weeksPaid) + ". " + (m.autorenew ? "Next renewal" : "If you renew, next") + " gift odds: Pet Box " + Percent(m.weeksPaid * 2) + ", Gift Box " + Percent(m.weeksPaid) + ".";
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, weeks, showSender, 0);
            if (m.autorenew)
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Cancel my renewal.", SenderOf(p, OFF_CANCEL), 0, "Cancel renewal? No refund. Your coverage lasts until your paid week ends.", 0, false);
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Resume my renewal.", SenderOf(p, OFF_RESUME), 0);
        }
        else
        {
            if (known && m.weeksPaid)
            {
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: membership ended.", showSender, 0);
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Weeks as a member: " + std::to_string(m.weeksPaid) + ".", showSender, 0);
            }
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: not a member.", showSender, 0);
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, feeLine, showSender, 0);
            std::string confirm = std::string(p == P_CLUB ? "Join " : "Sign up for ") + info.fullName + " for " + Money(premium) + " a week? It renews every 7 days until you cancel.";
            AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, std::string(info.joinLabel) + " " + Money(premium) + " a week.", SenderOf(p, OFF_JOIN), 0, confirm, premium, false);
        }
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back", SenderOf(p, OFF_BACK), 0);
        SendGossipMenuFor(player, info.text, creature);
    }

    void Join(Player* player, Creature* creature, uint32 p)
    {
        uint32 guid = player->GetGUID().GetCounter();
        Member m;
        if (!GetMember(p, guid, m))
            m.guid = guid;
        if (m.periodEnd > Now())
            return;

        if (!Pay(player, p, m, false))
        {
            Conf conf = GetConf();
            Whisper(player, creature, "Come back when your purse is heavier, friend. The fee is " + Money(conf.product[p].premiumGold[BracketOf(player->GetLevel())] * 10000) + ".");
            return;
        }
        Whisper(player, creature, PRODUCT[p].welcome);
    }

    void SetRenewal(Player* player, Creature* creature, uint32 p, bool autorenew)
    {
        Member m;
        if (!GetMember(p, player->GetGUID().GetCounter(), m) || m.periodEnd <= Now() || m.autorenew == autorenew)
            return;
        m.autorenew = autorenew;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        SaveRow(trans, p, m);
        CharacterDatabase.CommitTransaction(trans);
        PutMember(p, m);
        Whisper(player, creature, autorenew ? "Back on the books! Your membership will renew as usual." : "Renewal canceled. Your coverage runs until your paid week ends. No hard feelings... well, some.");
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): {} renewal {}.", player->GetName(), m.guid, PRODUCT[p].logName, autorenew ? "resumed" : "canceled");
    }

    void LoadConf()
    {
        Conf conf;
        conf.exchangeEnable = sConfigMgr->GetOption<bool>("TofuExchange.Enable", false);
        Conf const defaults;
        for (uint32 p = 0; p < PRODUCTS; ++p)
        {
            std::string prefix = std::string("TofuExchange.") + PRODUCT[p].confName + ".";
            conf.product[p].enable = sConfigMgr->GetOption<bool>(prefix + "Enable", false);
            for (uint32 i = 0; i < BRACKETS; ++i)
            {
                conf.product[p].premiumGold[i] = sConfigMgr->GetOption<uint32>(prefix + "Premium." + BRACKET_KEY[i], defaults.product[p].premiumGold[i]);
                if (PRODUCT[p].hasCap)
                    conf.product[p].capGold[i] = sConfigMgr->GetOption<uint32>(prefix + "Cap." + BRACKET_KEY[i], defaults.product[p].capGold[i]);
            }
        }
        {
            std::lock_guard<std::mutex> guard(sLock);
            sConf = conf;
        }
        ProductConf const& club = conf.product[P_CLUB];
        ProductConf const& assurance = conf.product[P_ASSURANCE];
        auto capText = [&club](uint32 i) { return club.capGold[i] ? std::to_string(club.capGold[i]) : std::string("none"); };
        LOG_INFO("module", "mod-tofu-exchange: repair rebate club {} (premium/cap gold {}/{}, {}/{}, {}/{}, {}/{}, {}/{}).", conf.exchangeEnable && club.enable ? "enabled" : "disabled", club.premiumGold[0], capText(0), club.premiumGold[1], capText(1), club.premiumGold[2], capText(2), club.premiumGold[3], capText(3), club.premiumGold[4], capText(4));
        LOG_INFO("module", "mod-tofu-exchange: spirit express {} (premium gold {}, {}, {}, {}, {}).", conf.exchangeEnable && assurance.enable ? "enabled" : "disabled", assurance.premiumGold[0], assurance.premiumGold[1], assurance.premiumGold[2], assurance.premiumGold[3], assurance.premiumGold[4]);
    }

    // A deleted character's rows, both products: in the core's delete transaction, and from memory (pending repairs included).
    void Forget(CharacterDatabaseTransaction trans, uint32 guid)
    {
        trans->Append("DELETE FROM `tofu_exchange_membership` WHERE `guid` = {}", guid);
        bool had = false;
        {
            std::lock_guard<std::mutex> guard(sLock);
            for (auto& members : sMembers)
                had = members.erase(guid) > 0 || had;
            CountRows();
        }
        if (had)
            LOG_INFO("module", "mod-tofu-exchange: deleted membership row(s) of character {}.", guid);
    }

    // Rows whose character no longer exists (deleted while this module was not loaded, or with plain SQL). Runs at startup, before LoadMembers and before any login.
    void PurgeOrphans()
    {
        uint64 orphans = 0;
        if (QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM `tofu_exchange_membership` m LEFT JOIN `characters` c ON c.`guid` = m.`guid` WHERE c.`guid` IS NULL"))
            orphans = result->Fetch()[0].Get<uint64>();
        if (!orphans)
            return;
        CharacterDatabase.DirectExecute("DELETE m FROM `tofu_exchange_membership` m LEFT JOIN `characters` c ON c.`guid` = m.`guid` WHERE c.`guid` IS NULL");
        LOG_INFO("module", "mod-tofu-exchange: removed {} membership row(s) of deleted characters.", orphans);
    }

    void LoadMembers()
    {
        PurgeOrphans();
        std::array<std::unordered_map<uint32, Member>, PRODUCTS> loaded;
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `product`, `autorenew`, `period_end`, `weeks_paid`, `premium_copper`, `cap_copper`, `rebated_copper` FROM `tofu_exchange_membership` WHERE `product` BETWEEN 1 AND {}", PRODUCTS))
        {
            do
            {
                Field* fields = result->Fetch();
                Member m;
                m.guid = fields[0].Get<uint32>();
                uint32 p = uint32(fields[1].Get<uint8>()) - 1;
                m.autorenew = fields[2].Get<uint8>() != 0;
                m.periodEnd = fields[3].Get<uint32>();
                m.weeksPaid = fields[4].Get<uint32>();
                m.premium = fields[5].Get<uint32>();
                m.cap = fields[6].Get<uint32>();
                m.rebated = fields[7].Get<uint32>();
                loaded[p].emplace(m.guid, std::move(m));
            } while (result->NextRow());
        }
        std::lock_guard<std::mutex> guard(sLock);
        sMembers = std::move(loaded);
        CountRows();
        LOG_INFO("module", "mod-tofu-exchange: loaded {} repair rebate club and {} spirit express membership row(s).", sMembers[P_CLUB].size(), sMembers[P_ASSURANCE].size());
    }

    void AddHubOption(Player* player)
    {
        for (uint32 p = 0; p < PRODUCTS; ++p)
            if (Enabled(p))
                AddGossipItemFor(player, GOSSIP_ICON_INTERACT_1, PRODUCT[p].hubLabel, SenderOf(p, OFF_SHOW), 0);
    }

    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 /*action*/)
    {
        if (sender < SENDER_FIRST || sender > SENDER_LAST)
            return false;
        uint32 p = (sender - SENDER_FIRST) / SENDER_BLOCK;
        uint32 offset = (sender - SENDER_FIRST) % SENDER_BLOCK;
        if (p >= PRODUCTS || offset == OFF_BACK || !Enabled(p))
            return false;
        switch (offset)
        {
            case OFF_JOIN:
                Join(player, creature, p);
                break;
            case OFF_CANCEL:
                SetRenewal(player, creature, p, false);
                break;
            case OFF_RESUME:
                SetRenewal(player, creature, p, true);
                break;
            default:
                break;
        }
        ShowPage(player, creature, p);
        return true;
    }

    bool AssuranceActive(Player* player)
    {
        if (!player || !sRows.load() || !Enabled(P_ASSURANCE))
            return false;
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers[P_ASSURANCE].find(player->GetGUID().GetCounter());
        return it != sMembers[P_ASSURANCE].end() && it->second.periodEnd > Now();
    }

    uint32 WeeksPaid(uint32 guid, uint32 product)
    {
        if (!sRows.load())
            return 0;
        std::lock_guard<std::mutex> guard(sLock);
        for (uint32 p = 0; p < PRODUCTS; ++p)
            if (ProductId(p) == product)
                if (auto it = sMembers[p].find(guid); it != sMembers[p].end())
                    return it->second.weeksPaid;
        return 0;
    }

    std::vector<Subscription> Subscriptions(uint32 guid, uint8 level)
    {
        std::vector<Subscription> out;
        if (!sRows.load())
            return out;
        uint32 now = Now();
        std::lock_guard<std::mutex> guard(sLock);
        if (!sConf.exchangeEnable)
            return out;
        for (uint32 p = 0; p < PRODUCTS; ++p)
        {
            if (!sConf.product[p].enable)
                continue;
            auto it = sMembers[p].find(guid);
            if (it == sMembers[p].end() || !it->second.periodEnd)
                continue;
            Member const& m = it->second;
            bool running = m.periodEnd > now;
            if (!m.autorenew && !running)              // canceled and run out; the row closes at the next login
                continue;
            out.push_back({ ProductId(p), m.autorenew ? sConf.product[p].premiumGold[BracketOf(level)] * 10000 : 0, running ? m.periodEnd - now : 0, m.autorenew });
        }
        return out;
    }
}

using namespace TofuExchange::Club;

class TofuExchangeMembershipPlayer : public PlayerScript
{
public:
    TofuExchangeMembershipPlayer() : PlayerScript("TofuExchangeMembershipPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_BEFORE_DURABILITY_REPAIR, PLAYERHOOK_ON_DELETE_FROM_DB }) { }

    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        Forget(trans, guid);
    }

    void OnPlayerLogin(Player* player) override
    {
        if (player && sRows.load())
            for (uint32 p = 0; p < PRODUCTS; ++p)
                ProcessDeadlines(player, p);
    }

    // The core calls this after the logout save; a rebate is mail (written to the database), so it is still delivered.
    void OnPlayerLogout(Player* player) override
    {
        if (player && sRows.load())
            FlushRepairs(player);
    }

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (!player || !sRows.load() || !player->IsInWorld())
            return;
        uint32 guid = player->GetGUID().GetCounter();
        bool pending = false;
        std::array<bool, PRODUCTS> due = {};
        bool any = false;
        {
            std::lock_guard<std::mutex> guard(sLock);
            uint32 now = Now();
            for (uint32 p = 0; p < PRODUCTS; ++p)
            {
                auto it = sMembers[p].find(guid);
                if (it == sMembers[p].end())
                    continue;
                any = true;
                if (p == P_CLUB)
                    pending = !it->second.pending.empty();
                due[p] = it->second.periodEnd && it->second.periodEnd <= now;
            }
        }
        if (!any)
            return;
        if (pending)
            FlushRepairs(player);
        for (uint32 p = 0; p < PRODUCTS; ++p)
            if (due[p])
                ProcessDeadlines(player, p);
    }

    void OnPlayerBeforeDurabilityRepair(Player* player, ObjectGuid /*npcGUID*/, ObjectGuid itemGUID, float& discountMod, uint8 guildBank) override
    {
        if (player)
            QueueRepair(player, itemGUID, discountMod, guildBank != 0);
    }
};

class TofuExchangeMembershipWorld : public WorldScript
{
public:
    TofuExchangeMembershipWorld() : WorldScript("TofuExchangeMembershipWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadConf();
    }

    void OnStartup() override
    {
        LoadMembers();
    }
};

void AddSC_tofu_exchange_membership()
{
    new TofuExchangeMembershipPlayer();
    new TofuExchangeMembershipWorld();
}
