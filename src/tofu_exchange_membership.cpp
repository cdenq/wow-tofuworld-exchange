/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): Coinwhistle Repair Rebate Club, a weekly per-character membership sold by Gizzlo Coinwhistle (creature 900080).
 *
 * Membership: joining at Gizzlo takes the week's premium (by the character's level bracket at payment) and starts a 7-day real-time period with that bracket's rebate cap. At the deadline the premium is taken again (renewal) and the next period runs from the old deadline; a deadline missed while offline is handled at login, one payment per missed week, stopping at the first payment the character cannot afford. Cancel stops renewal without a refund; the period runs out and the membership ends. Every payment, failed renewal, and end sends a mail. Lifetime weeks paid are kept forever.
 * Member Exclusive: on each payment, with N = weeks paid before it, N% chance of Landro's Pet Box (50301) and N/2% chance of Landro's Gift Box (54218), rolled independently, mailed separately.
 * Rebate: PlayerScript::OnPlayerBeforeDurabilityRepair fires before the core repairs (one item or Repair All) with the final discount and the guild-bank flag, but no cost and no after-repair hook exists. So the module computes each damaged item's cost with the core's own formula (Player::DurabilityRepair) and, on the player's next update, rebates the items now at full durability: the core restores an item only when its charge (own gold or guild bank) succeeded. The rebate is mailed at once, limited by the period's cap.
 * State: acore_characters.tofu_exchange_membership (product 1), loaded once at startup into memory and written on every change. Bots never talk to Gizzlo, so they never have a row; their repairs leave after one map lookup.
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
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace TofuExchange::Club
{
    constexpr uint32 NPC_ENTRY = 900080;
    constexpr uint32 TEXT_CLUB = 900077;
    constexpr uint8 PRODUCT_REBATE = 1;
    constexpr uint32 WEEK = 7 * 24 * 3600;
    constexpr uint32 ITEM_PET_BOX = 50301;
    constexpr uint32 ITEM_GIFT_BOX = 54218;
    constexpr uint32 MAX_CATCHUP = 520;                // payments handled in one go (10 years of missed weeks)

    constexpr uint32 SENDER_SHOW = SENDER_FIRST;       // status lines and the option on the hub
    constexpr uint32 SENDER_JOIN = SENDER_FIRST + 1;
    constexpr uint32 SENDER_CANCEL = SENDER_FIRST + 2;
    constexpr uint32 SENDER_RESUME = SENDER_FIRST + 3;
    constexpr uint32 SENDER_BACK = SENDER_FIRST + 4;

    constexpr uint32 BRACKETS = 5;
    uint8 const BRACKET_MAX_LEVEL[BRACKETS] = { 29, 59, 69, 79, 255 };
    char const* const BRACKET_KEY[BRACKETS] = { "1to29", "30to59", "60to69", "70to79", "80" };

    struct Conf
    {
        bool exchangeEnable = false;
        bool enable = false;
        std::array<uint32, BRACKETS> premiumGold = { 1, 5, 15, 30, 75 };
        std::array<uint32, BRACKETS> capGold = { 10, 50, 150, 300, 750 };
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
        uint32 cap = 0;                                // copper of rebates the current period allows
        uint32 rebated = 0;                            // copper rebated in the current period
        std::vector<PendingRepair> pending;            // repairs waiting for the next update
        bool pendingGuildBank = false;
    };

    std::mutex sLock;                                  // guards sConf and sMembers
    Conf sConf;
    std::unordered_map<uint32, Member> sMembers;       // key: character GUID counter
    std::atomic<uint32> sRows{ 0 };

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    Conf GetConf()
    {
        std::lock_guard<std::mutex> guard(sLock);
        return sConf;
    }

    bool Enabled()
    {
        Conf conf = GetConf();
        return conf.exchangeEnable && conf.enable;
    }

    bool GetMember(uint32 guid, Member& out)
    {
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers.find(guid);
        if (it == sMembers.end())
            return false;
        out = it->second;
        return true;
    }

    // Writes the stored fields back; the pending repair list in memory is left as it is.
    void PutMember(Member const& member)
    {
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sMembers.find(member.guid);
        if (it == sMembers.end())
        {
            Member stored = member;
            stored.pending.clear();
            sMembers.emplace(member.guid, std::move(stored));
            sRows = uint32(sMembers.size());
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

    void SaveRow(CharacterDatabaseTransaction trans, Member const& m)
    {
        trans->Append("REPLACE INTO `tofu_exchange_membership` (`guid`, `product`, `autorenew`, `period_end`, `weeks_paid`, `premium_copper`, `cap_copper`, `rebated_copper`) VALUES ({}, {}, {}, {}, {}, {}, {}, {})", m.guid, PRODUCT_REBATE, m.autorenew ? 1 : 0, m.periodEnd, m.weeksPaid, m.premium, m.cap, m.rebated);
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

    // Takes one week's premium. start = when the new period begins (now when joining, the old deadline when renewing). On a failed renewal the membership ends.
    bool Pay(Player* player, Member& m, uint32 start, bool renewal)
    {
        Conf conf = GetConf();
        uint32 bracket = BracketOf(player->GetLevel());
        uint32 premium = conf.premiumGold[bracket] * 10000;
        uint32 cap = conf.capGold[bracket] * 10000;
        std::string name = player->GetName();

        if (!player->HasEnoughMoney(premium))
        {
            if (!renewal)
                return false;
            m.periodEnd = 0;
            m.autorenew = false;
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            SaveRow(trans, m);
            SendMail(trans, player, "Repair Rebate Club: Membership Canceled", name + ",\n\nI tried to collect your weekly fee of " + Money(premium) + ", and your coin purse came up short. Rules are rules, so your Repair Rebate Club membership has been canceled.\n\nYour " + std::to_string(m.weeksPaid) + " weeks as a member stay on my books. Stop by any time with the fee and we will pick up right where we left off.\n\nRegretfully (and with interest),\nGizzlo", 0, {});
            CharacterDatabase.CommitTransaction(trans);
            PutMember(m);
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): rebate club renewal failed, fee {}, has {}; membership canceled after {} weeks.", name, m.guid, Money(premium), Money(player->GetMoney()), m.weeksPaid);
            return false;
        }

        player->ModifyMoney(-int32(premium));
        uint32 weeksBefore = m.weeksPaid;
        m.weeksPaid = weeksBefore + 1;
        m.periodEnd = start + WEEK;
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
        SaveRow(trans, m);
        SendMail(trans, player, "Repair Rebate Club: Payment Received", "Greetings, " + name + "!\n\nGizzlo Coinwhistle here, confirming that your weekly membership fee of " + Money(premium) + " has been collected. Your repairs are covered for the next 7 days, up to " + Money(cap) + ".\n\nWeeks as a member: " + std::to_string(m.weeksPaid) + ".\n\nEvery copper you hand a blacksmith comes straight back to you. That is the Steamwheedle guarantee!\n\nYour friend in finance,\nGizzlo", 0, {});
        if (!gifts.empty())
            SendMail(trans, player, "Member Exclusive: A Gift from Gizzlo", name + ",\n\nAs a thank-you for " + std::to_string(weeksBefore) + " weeks of loyal membership, the Cartel has authorized a Member Exclusive gift, attached. Do not ask where it came from. Booty Bay customs certainly did not.\n\nGizzlo", 0, gifts);
        CharacterDatabase.CommitTransaction(trans);
        PutMember(m);

        LOG_INFO("module", "mod-tofu-exchange: {} ({}): rebate club {} paid {} (level {}, cap {}), week {}, period ends {}; gift roll pet {}% {}, gift {} {}.", name, m.guid, renewal ? "renewal" : "join", Money(premium), uint32(player->GetLevel()), Money(cap), m.weeksPaid, m.periodEnd, std::min<uint32>(weeksBefore, 100), petBox ? "won" : "no", Percent(weeksBefore), giftBox ? "won" : "no");
        return true;
    }

    // Handles every deadline that has passed: renewals (one per missed week) or the end of a canceled membership.
    void ProcessDeadlines(Player* player)
    {
        if (!Enabled())
            return;
        Member m;
        if (!GetMember(player->GetGUID().GetCounter(), m))
            return;

        uint32 now = Now();
        for (uint32 i = 0; i < MAX_CATCHUP && m.periodEnd && m.periodEnd <= now; ++i)
        {
            if (!m.autorenew)
            {
                m.periodEnd = 0;
                CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
                SaveRow(trans, m);
                SendMail(trans, player, "Repair Rebate Club: Membership Ended", player->GetName() + ",\n\nYour paid week is up and, as you asked, I did not renew. Your " + std::to_string(m.weeksPaid) + " weeks as a member stay on my books whenever you want back in.\n\nGizzlo", 0, {});
                CharacterDatabase.CommitTransaction(trans);
                PutMember(m);
                LOG_INFO("module", "mod-tofu-exchange: {} ({}): rebate club membership ended (canceled) after {} weeks.", player->GetName(), m.guid, m.weeksPaid);
                return;
            }
            if (!Pay(player, m, m.periodEnd, true))
                return;
        }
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
        if (!sRows.load() || !Enabled())
            return;
        uint32 guid = player->GetGUID().GetCounter();
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sMembers.find(guid);
            if (it == sMembers.end() || it->second.periodEnd <= Now())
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
        auto it = sMembers.find(guid);
        if (it == sMembers.end())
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
            auto it = sMembers.find(guid);
            if (it == sMembers.end() || it->second.pending.empty())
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

        uint32 left = m.cap > m.rebated ? m.cap - m.rebated : 0;
        uint32 amount = std::min(paid, left);
        if (!amount)
        {
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): repair of {} ({}) not rebated, this week's cap of {} is used.", player->GetName(), guid, Money(paid), guildBank ? "guild bank" : "own gold", Money(m.cap));
            return;
        }

        m.rebated += amount;
        uint32 leftAfter = m.cap - m.rebated;
        std::string first = amount == paid ? "Your repair bill of " + Money(amount) + " is covered, as promised." : "Your repair bill was " + Money(paid) + ". I've covered " + Money(amount) + ", which uses up this week's coverage of " + Money(m.cap) + ".";
        std::string body = first + " Coverage left this week: " + Money(leftAfter) + " of " + Money(m.cap) + ".\n\nGizzlo";

        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        SaveRow(trans, m);
        SendMail(trans, player, "Repair Rebate: " + Money(amount), body, amount, {});
        CharacterDatabase.CommitTransaction(trans);
        PutMember(m);
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): repair of {} ({}) rebated {}, {} of {} left this week.", player->GetName(), guid, Money(paid), guildBank ? "guild bank" : "own gold", Money(amount), Money(leftAfter), Money(m.cap));
    }

    void ShowPage(Player* player, Creature* creature)
    {
        ClearGossipMenuFor(player);
        Conf conf = GetConf();
        uint32 bracket = BracketOf(player->GetLevel());
        uint32 premium = conf.premiumGold[bracket] * 10000;
        uint32 cap = conf.capGold[bracket] * 10000;
        uint32 now = Now();

        Member m;
        bool known = GetMember(player->GetGUID().GetCounter(), m);
        bool active = known && m.periodEnd > now;
        std::string feeLine = "Your fee: " + Money(premium) + " a week, covering up to " + Money(cap) + " in repairs.";

        if (active)
        {
            uint32 left = m.cap > m.rebated ? m.cap - m.rebated : 0;
            if (m.autorenew)
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: member, renews in " + Remaining(m.periodEnd, now) + " for " + Money(premium) + ".", SENDER_SHOW, 0);
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: canceled, coverage ends in " + Remaining(m.periodEnd, now) + ".", SENDER_SHOW, 0);
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Coverage left this week: " + Money(left) + " of " + Money(m.cap) + ".", SENDER_SHOW, 0);
            std::string weeks = "Weeks as a member: " + std::to_string(m.weeksPaid) + ". " + (m.autorenew ? "Next renewal" : "If you renew, next") + " gift odds: Pet Box " + Percent(m.weeksPaid * 2) + ", Gift Box " + Percent(m.weeksPaid) + ".";
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, weeks, SENDER_SHOW, 0);
            if (m.autorenew)
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Cancel my renewal.", SENDER_CANCEL, 0, "Cancel renewal? No refund. Your coverage lasts until your paid week ends.", 0, false);
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Resume my renewal.", SENDER_RESUME, 0);
        }
        else
        {
            if (known && m.weeksPaid)
            {
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: membership ended.", SENDER_SHOW, 0);
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Weeks as a member: " + std::to_string(m.weeksPaid) + ".", SENDER_SHOW, 0);
            }
            else
                AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Status: not a member.", SENDER_SHOW, 0);
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, feeLine, SENDER_SHOW, 0);
            AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Join the club for " + Money(premium) + " a week.", SENDER_JOIN, 0, "Join the Coinwhistle Repair Rebate Club for " + Money(premium) + " a week? It renews every 7 days until you cancel.", premium, false);
        }
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back.", SENDER_BACK, 0);
        SendGossipMenuFor(player, TEXT_CLUB, creature);
    }

    void Join(Player* player, Creature* creature)
    {
        uint32 guid = player->GetGUID().GetCounter();
        Member m;
        if (!GetMember(guid, m))
            m.guid = guid;
        if (m.periodEnd > Now())
            return;

        if (!Pay(player, m, Now(), false))
        {
            Conf conf = GetConf();
            Whisper(player, creature, "Come back when your purse is heavier, friend. The fee is " + Money(conf.premiumGold[BracketOf(player->GetLevel())] * 10000) + ".");
            return;
        }
        Whisper(player, creature, "Welcome to the club, $n! Your repairs are covered for the next 7 days.");
    }

    void SetRenewal(Player* player, Creature* creature, bool autorenew)
    {
        Member m;
        if (!GetMember(player->GetGUID().GetCounter(), m) || m.periodEnd <= Now() || m.autorenew == autorenew)
            return;
        m.autorenew = autorenew;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        SaveRow(trans, m);
        CharacterDatabase.CommitTransaction(trans);
        PutMember(m);
        Whisper(player, creature, autorenew ? "Back on the books! Your membership will renew as usual." : "Renewal canceled. Your coverage runs until your paid week ends. No hard feelings... well, some.");
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): rebate club renewal {}.", player->GetName(), m.guid, autorenew ? "resumed" : "canceled");
    }

    void LoadConf()
    {
        Conf conf;
        conf.exchangeEnable = sConfigMgr->GetOption<bool>("TofuExchange.Enable", false);
        conf.enable = sConfigMgr->GetOption<bool>("TofuExchange.Rebate.Enable", false);
        Conf const defaults;
        for (uint32 i = 0; i < BRACKETS; ++i)
        {
            conf.premiumGold[i] = sConfigMgr->GetOption<uint32>(std::string("TofuExchange.Rebate.Premium.") + BRACKET_KEY[i], defaults.premiumGold[i]);
            conf.capGold[i] = sConfigMgr->GetOption<uint32>(std::string("TofuExchange.Rebate.Cap.") + BRACKET_KEY[i], defaults.capGold[i]);
        }
        {
            std::lock_guard<std::mutex> guard(sLock);
            sConf = conf;
        }
        LOG_INFO("module", "mod-tofu-exchange: repair rebate club {} (premium/cap gold {}/{}, {}/{}, {}/{}, {}/{}, {}/{}).", conf.exchangeEnable && conf.enable ? "enabled" : "disabled", conf.premiumGold[0], conf.capGold[0], conf.premiumGold[1], conf.capGold[1], conf.premiumGold[2], conf.capGold[2], conf.premiumGold[3], conf.capGold[3], conf.premiumGold[4], conf.capGold[4]);
    }

    void LoadMembers()
    {
        std::unordered_map<uint32, Member> loaded;
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `autorenew`, `period_end`, `weeks_paid`, `premium_copper`, `cap_copper`, `rebated_copper` FROM `tofu_exchange_membership` WHERE `product` = {}", PRODUCT_REBATE))
        {
            do
            {
                Field* fields = result->Fetch();
                Member m;
                m.guid = fields[0].Get<uint32>();
                m.autorenew = fields[1].Get<uint8>() != 0;
                m.periodEnd = fields[2].Get<uint32>();
                m.weeksPaid = fields[3].Get<uint32>();
                m.premium = fields[4].Get<uint32>();
                m.cap = fields[5].Get<uint32>();
                m.rebated = fields[6].Get<uint32>();
                loaded.emplace(m.guid, std::move(m));
            } while (result->NextRow());
        }
        std::lock_guard<std::mutex> guard(sLock);
        sMembers = std::move(loaded);
        sRows = uint32(sMembers.size());
        LOG_INFO("module", "mod-tofu-exchange: loaded {} repair rebate club membership row(s).", sMembers.size());
    }

    void AddHubOption(Player* player)
    {
        if (Enabled())
            AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Repair Rebate Club", SENDER_SHOW, 0);
    }

    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 /*action*/)
    {
        if (sender < SENDER_FIRST || sender > SENDER_LAST || sender == SENDER_BACK || !Enabled())
            return false;
        switch (sender)
        {
            case SENDER_JOIN:
                Join(player, creature);
                break;
            case SENDER_CANCEL:
                SetRenewal(player, creature, false);
                break;
            case SENDER_RESUME:
                SetRenewal(player, creature, true);
                break;
            default:
                break;
        }
        ShowPage(player, creature);
        return true;
    }
}

using namespace TofuExchange::Club;

class TofuExchangeMembershipPlayer : public PlayerScript
{
public:
    TofuExchangeMembershipPlayer() : PlayerScript("TofuExchangeMembershipPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_BEFORE_DURABILITY_REPAIR }) { }

    void OnPlayerLogin(Player* player) override
    {
        if (player && sRows.load())
            ProcessDeadlines(player);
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
        bool due = false;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sMembers.find(guid);
            if (it == sMembers.end())
                return;
            pending = !it->second.pending.empty();
            due = it->second.periodEnd && it->second.periodEnd <= Now();
        }
        if (pending)
            FlushRepairs(player);
        if (due)
            ProcessDeadlines(player);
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
