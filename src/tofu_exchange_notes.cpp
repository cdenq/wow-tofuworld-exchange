/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): the Coinwhistle Mint (Chris, 2026-12-20 and 2026-12-21). Code identifiers keep the internal name Notes.
 *
 * Steamwheedle Doubloons are items 900149 to 900153 (module SQL tofu_exchange_2026_12_20_00_bearer_notes): one name and one icon (display 47816, the Golden Pig Coin's) for all five, worth 1,000, 5,000, 10,000, 25,000, and 100,000 gold, common to legendary quality, stack 200, not bound. Their BuyPrice and SellPrice are both the face value, so any vendor buys them back at face and no gold is made or lost; they let a character carry gold past the core's gold cap.
 * Gizzlo's hub option opens a page (npc_text 900086) with:
 *   Buy doubloons: the vendor window of npc_vendor list 900087, a list-only entry with no creature_template row (SendListInventory(guid, 900087) stores it as the session's current vendor, and the core's buy handler sells from it).
 *   Break down my doubloons: every doubloon in the bags becomes doubloons of the next size down (100,000 = 4 x 25,000; 25,000 = 2 x 10,000 + 5,000; 10,000 = 2 x 5,000; 5,000 = 5 x 1,000; 1,000 stays).
 *   Change up my doubloons: the face value of every doubloon in the bags, paid back in the fewest doubloons (largest first).
 * Both swaps run at once (no confirm box; Chris, 2026-12-20), only on the bags (backpack and ordinary bags; the bank is left alone), and only when the result fits in the slots the old doubloons free plus the empty ones; otherwise nothing changes and Gizzlo says how many more slots are needed. No gold moves, so the gold cap and Blackwater Lending play no part.
 * Off unless TofuExchange.Enable and TofuExchange.Notes.Enable are 1. Bots never talk to Gizzlo.
 * Guards that run whatever the switches say:
 *   Selling: the core's WorldSession::HandleSellItemOpcode computes SellPrice x count in 32 bits and checks the gold cap with MAX_MONEY_AMOUNT - that, so a stack worth more than the cap (2,147,483,646 copper, about 214,748 gold; for example three 100,000 gold doubloons) wraps and the seller loses the doubloons for a wrong amount. PlayerScript::OnPlayerCanSellItem refuses a doubloon stack whose value does not fit in the seller's purse, with a message to split the stack.
 *   Buying: Gizzlo's prices never get a reputation discount (OnPlayerGetReputationPriceDiscount sets 1 for creature 900080), so a doubloon can never be bought below the face value any vendor pays for it.
 */

#include "tofu_exchange_notes.h"

#include "Bag.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "GossipDef.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerScript.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "WorldScript.h"
#include "WorldSession.h"

#include <array>
#include <atomic>
#include <string>
#include <vector>

namespace TofuExchange::Notes
{
    constexpr uint32 NPC_ENTRY = 900080;                 // Gizzlo, the mail sender
    constexpr uint32 TEXT_PAGE = 900086;
    constexpr uint32 VENDOR_NOTES = 900087;              // npc_vendor list only (no creature_template)

    constexpr uint32 SENDER_SHOW = 60;
    constexpr uint32 SENDER_BUY = 61;
    constexpr uint32 SENDER_BREAK = 62;
    constexpr uint32 SENDER_UP = 63;
    constexpr uint32 SENDER_BACK = 64;

    constexpr uint32 NOTES = 5;
    // Smallest first. The gold values must match the items' BuyPrice and SellPrice in the module SQL.
    constexpr std::array<uint32, NOTES> NOTE_ENTRY = { 900149, 900150, 900151, 900152, 900153 };
    constexpr std::array<uint32, NOTES> NOTE_GOLD = { 1000, 5000, 10000, 25000, 100000 };

    using Counts = std::array<uint32, NOTES>;

    struct Stack
    {
        uint8 bag = 0;
        uint8 slot = 0;
    };

    std::atomic<bool> sEnabled{ false };

    int32 IndexOf(uint32 entry)
    {
        for (uint32 i = 0; i < NOTES; ++i)
            if (NOTE_ENTRY[i] == entry)
                return int32(i);
        return -1;
    }

    bool IsNote(uint32 entry)
    {
        return IndexOf(entry) >= 0;
    }

    uint64 TotalGold(Counts const& counts)
    {
        uint64 total = 0;
        for (uint32 i = 0; i < NOTES; ++i)
            total += uint64(counts[i]) * NOTE_GOLD[i];
        return total;
    }

    std::string Commas(uint64 value)
    {
        std::string digits = std::to_string(value);
        std::string out;
        int n = 0;
        for (auto it = digits.rbegin(); it != digits.rend(); ++it, ++n)
        {
            if (n && n % 3 == 0)
                out.insert(out.begin(), ',');
            out.insert(out.begin(), *it);
        }
        return out;
    }

    // "1 x 100,000g, 1 x 25,000g, and 2 x 1,000g doubloons", largest first.
    std::string Describe(Counts const& counts)
    {
        std::vector<std::string> parts;
        for (int32 i = NOTES - 1; i >= 0; --i)
            if (counts[i])
                parts.push_back(std::to_string(counts[i]) + " x " + Commas(NOTE_GOLD[i]) + "g");
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i)
        {
            if (i)
                out += parts.size() == 2 ? " and " : (i + 1 == parts.size() ? ", and " : ", ");
            out += parts[i];
        }
        return out + " doubloons";
    }

    // Every note one size down; the face value stays the same.
    Counts BreakDown(Counts const& held)
    {
        Counts out = {};
        out[0] += held[0];               // 1,000 stays
        out[0] += held[1] * 5;           // 5,000 = 5 x 1,000
        out[1] += held[2] * 2;           // 10,000 = 2 x 5,000
        out[2] += held[3] * 2;           // 25,000 = 2 x 10,000 + 5,000
        out[1] += held[3];
        out[3] += held[4] * 4;           // 100,000 = 4 x 25,000
        return out;
    }

    // The same face value in the fewest notes, largest first. Every value is a multiple of 1,000, so the sum is always paid exactly.
    Counts ChangeUp(Counts const& held)
    {
        uint64 thousands = TotalGold(held) / 1000;
        Counts out = {};
        for (int32 i = NOTES - 1; i >= 0; --i)
        {
            uint32 unit = NOTE_GOLD[i] / 1000;
            out[i] = uint32(thousands / unit);
            thousands %= unit;
        }
        return out;
    }

    // Notes and free slots in the backpack and ordinary bags (container subclass 0; profession bags cannot hold notes). Keyring and bank are not read.
    void Scan(Player* player, Counts& held, std::vector<Stack>& stacks, uint32& freeSlots)
    {
        held = {};
        stacks.clear();
        freeSlots = 0;
        auto look = [&](Item* item, uint8 bag, uint8 slot)
        {
            if (!item)
            {
                ++freeSlots;
                return;
            }
            int32 i = IndexOf(item->GetEntry());
            if (i < 0)
                return;
            held[i] += item->GetCount();
            stacks.push_back({ bag, slot });
        };
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            look(player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), INVENTORY_SLOT_BAG_0, slot);
        for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        {
            Bag* bag = player->GetBagByPos(bagSlot);
            if (!bag || !bag->GetTemplate() || bag->GetTemplate()->SubClass != ITEM_SUBCLASS_CONTAINER)
                continue;
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                look(bag->GetItemByPos(uint8(slot)), bagSlot, uint8(slot));
        }
    }

    // Bag slots the counts fill, at the items' stack size. False when an item template is missing.
    bool SlotsNeeded(Counts const& counts, uint32& slots)
    {
        slots = 0;
        for (uint32 i = 0; i < NOTES; ++i)
        {
            if (!counts[i])
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(NOTE_ENTRY[i]);
            if (!proto)
                return false;
            uint32 stack = std::max<uint32>(proto->GetMaxStackSize(), 1);
            slots += (counts[i] + stack - 1) / stack;
        }
        return true;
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

    // Only if the bags refused what the slot count said would fit: the rest goes by mail, so no note is ever lost.
    void MailRest(Player* player, uint32 index, uint32 count)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(NOTE_ENTRY[index]);
        uint32 stack = proto ? std::max<uint32>(proto->GetMaxStackSize(), 1) : 1;
        while (count)
        {
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            MailDraft draft("Your doubloons", "Your bags were full, so here is the rest of your coin.\n\nGizzlo Coinwhistle");
            for (uint32 n = 0; n < MAX_MAIL_ITEMS && count; ++n)
            {
                uint32 put = std::min(count, stack);
                if (Item* item = Item::CreateItem(NOTE_ENTRY[index], put, player))
                {
                    item->SaveToDB(trans);
                    draft.AddItem(item);
                }
                count -= put;
            }
            draft.SendMailTo(trans, MailReceiver(player), MailSender(MAIL_CREATURE, NPC_ENTRY));
            CharacterDatabase.CommitTransaction(trans);
        }
        LOG_ERROR("module", "mod-tofu-exchange: {} ({}): mint mailed doubloons {} the bags refused.", player->GetName(), player->GetGUID().GetCounter(), NOTE_ENTRY[index]);
    }

    void Swap(Player* player, Creature* creature, bool up)
    {
        Counts held;
        std::vector<Stack> stacks;
        uint32 freeSlots = 0;
        Scan(player, held, stacks, freeSlots);

        if (held == Counts{})
        {
            Whisper(player, creature, "You've got no doubloons in your bags, $n. Nothing to change.");
            return;
        }

        Counts out = up ? ChangeUp(held) : BreakDown(held);
        if (out == held)
        {
            Whisper(player, creature, up ? "Your doubloons are already as big as they come, $n." : "Those are all 1,000g doubloons, $n. I don't strike anything smaller.");
            return;
        }

        uint32 needed = 0;
        if (!SlotsNeeded(out, needed))
        {
            Whisper(player, creature, "My coin stock is in a mess today. Come back later, $n.");
            LOG_ERROR("module", "mod-tofu-exchange: mint: an item template of 900149 to 900153 is missing.");
            return;
        }
        uint32 available = freeSlots + uint32(stacks.size());
        if (needed > available)
        {
            uint32 more = needed - available;
            Whisper(player, creature, "You'll need " + std::to_string(more) + " more free bag slot" + (more == 1 ? "" : "s") + " for that, $n.");
            return;
        }

        for (Stack const& s : stacks)
            player->DestroyItem(s.bag, s.slot, true);

        for (uint32 i = 0; i < NOTES; ++i)
        {
            uint32 count = out[i];
            if (!count)
                continue;
            ItemPosCountVec dest;
            uint32 noSpace = 0;
            InventoryResult msg = player->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, NOTE_ENTRY[i], count, &noSpace);
            uint32 stored = msg == EQUIP_ERR_OK ? count : count - std::min(noSpace, count);
            if (stored && !dest.empty())
            {
                if (Item* item = player->StoreNewItem(dest, NOTE_ENTRY[i], true))
                    player->SendNewItem(item, stored, true, false);
                else
                    stored = 0;
            }
            else
                stored = 0;
            if (stored < count)
                MailRest(player, i, count - stored);
        }

        Whisper(player, creature, std::string(up ? "All squared away" : "Broken down nice and small") + ", $n: " + Describe(out) + ".");
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): mint {} {} ({}g) to {}.", player->GetName(), player->GetGUID().GetCounter(), up ? "changed up" : "broke down", Describe(held), Commas(TotalGold(held)), Describe(out));
    }

    void ShowPage(Player* player, Creature* creature)
    {
        Counts held;
        std::vector<Stack> stacks;
        uint32 freeSlots = 0;
        Scan(player, held, stacks, freeSlots);
        uint64 total = TotalGold(held);
        std::string inBags = total ? "(" + Commas(total) + "g in your bags)" : "(none in your bags)";

        ClearGossipMenuFor(player);
        AddGossipItemFor(player, GOSSIP_ICON_VENDOR, "Buy doubloons.", SENDER_BUY, 0);
        AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Break down my doubloons " + inBags + ".", SENDER_BREAK, 0);
        AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Change up my doubloons " + inBags + ".", SENDER_UP, 0);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back.", SENDER_BACK, 0);
        SendGossipMenuFor(player, TEXT_PAGE, creature);
    }

    void AddHubOption(Player* player)
    {
        if (sEnabled.load())
            AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Coinwhistle Mint", SENDER_SHOW, 0);
    }

    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 /*action*/)
    {
        if (sender < SENDER_FIRST || sender > SENDER_LAST || sender == SENDER_BACK || !sEnabled.load())
            return false;
        switch (sender)
        {
            case SENDER_BUY:
                CloseGossipMenuFor(player);
                player->GetSession()->SendListInventory(creature->GetGUID(), VENDOR_NOTES);
                return true;
            case SENDER_BREAK:
                Swap(player, creature, false);
                break;
            case SENDER_UP:
                Swap(player, creature, true);
                break;
            default:
                break;
        }
        ShowPage(player, creature);
        return true;
    }

    void LoadConf()
    {
        bool exchange = sConfigMgr->GetOption<bool>("TofuExchange.Enable", false);
        bool notes = sConfigMgr->GetOption<bool>("TofuExchange.Notes.Enable", false);
        sEnabled = exchange && notes;
        LOG_INFO("module", "mod-tofu-exchange: coinwhistle mint {}.", sEnabled.load() ? "enabled" : "disabled");
    }
}

class TofuExchangeNotesPlayer : public PlayerScript
{
public:
    TofuExchangeNotesPlayer() : PlayerScript("TofuExchangeNotesPlayer", { PLAYERHOOK_CAN_SELL_ITEM, PLAYERHOOK_ON_GET_REPUTATION_PRICE_DISCOUNT }) { }

    using PlayerScript::OnPlayerGetReputationPriceDiscount;

    bool OnPlayerCanSellItem(Player* player, Item* item, Creature* /*creature*/) override
    {
        using namespace TofuExchange::Notes;
        if (!player || !item || IndexOf(item->GetEntry()) < 0)
            return true;
        uint64 value = uint64(item->GetTemplate()->SellPrice) * item->GetCount();
        uint64 money = player->GetMoney();
        uint64 room = money < MAX_MONEY_AMOUNT ? uint64(MAX_MONEY_AMOUNT) - money : 0;
        if (value < room)
            return true;
        ChatHandler(player->GetSession()).SendSysMessage("That stack of doubloons is worth " + Commas(value / 10000) + "g, but your purse can only hold " + Commas(room / 10000) + "g more. Split the stack and sell fewer doubloons at a time, or spend some gold first.");
        return false;
    }

    void OnPlayerGetReputationPriceDiscount(Player const* /*player*/, Creature const* creature, float& discount) override
    {
        if (creature && creature->GetEntry() == TofuExchange::Notes::NPC_ENTRY)
            discount = 1.0f;
    }
};

class TofuExchangeNotesWorld : public WorldScript
{
public:
    TofuExchangeNotesWorld() : WorldScript("TofuExchangeNotesWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        TofuExchange::Notes::LoadConf();
    }
};

void AddSC_tofu_exchange_notes()
{
    new TofuExchangeNotesPlayer();
    new TofuExchangeNotesWorld();
}
