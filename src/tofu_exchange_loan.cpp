/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): Blackwater Lending (named Steamwheedle Loans until 2026-12-14), a per-character loan sold by Gizzlo Coinwhistle (creature 900080).
 *
 * Borrowing: one loan at a time, of 1, 10, 50, 100, 500, or 1,000 gold; the character owes the amount plus TofuExchange.Loan.FeePercent. The loan has no deadline and no interest: it lasts until it is paid.
 * Collection: PlayerScript::OnPlayerMoneyChanged runs at the top of Player::ModifyMoney with the amount by reference, before anything changes. Every positive amount (loot, quest rewards, vendor sales, gold taken from mail, guild bank withdrawals, other modules' payouts) goes to the loan first, and only what is left over reaches the character. Each collection prints a system message with what is left. At Gizzlo the character can also pay from gold on hand ("Here's the rest of the loan").
 * Restrictions while a loan is open: no sending or returning mail (OnPlayerCanSendMail), no cash-on-delivery mail to the borrower (the same hook, at the sender), no trade on either side (OnPlayerCanInitTrade), no auction window or bids (MiscScript::CanSendAuctionHello, OnPlayerCanPlaceAuctionBid), no gold into a guild bank (GuildScript::OnMemberDepositMoney sets the amount to 0 before the transfer). The core has no hook on opening the mailbox or paying a COD mail, so Gizzlo also refuses to lend while a COD mail waits in the borrower's mailbox.
 * Paid off: the row is deleted, the restrictions lift at once, and a "Paid in Full" mail is sent on the character's next update (not from inside ModifyMoney).
 * State: acore_characters.tofu_exchange_loan, loaded once at startup into memory (after deleting rows of characters that no longer exist) and written on every change. Rows are deleted with the character (OnPlayerDeleteFromDB), because the core reuses character GUIDs. Bots never talk to Gizzlo, so they never have a row; every hook leaves after one atomic check.
 * Achievements: every payment is reported to mod-forever-journal (Journal::Island::OnLoanPayment).
 * While TofuExchange.Enable or TofuExchange.Loan.Enable is 0, loans are frozen: no page, no collection, no restrictions; open loans resume when it is turned back on.
 */

#include "tofu_exchange_loan.h"

#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GossipDef.h"
#include "Guild.h"
#include "GuildScript.h"
#include "Log.h"
#include "Mail.h"
#include "MiscScript.h"
#include "Player.h"
#include "PlayerScript.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "WorldScript.h"
#include "WorldSession.h"

#if __has_include("JournalTofuIsland.h")
#include "JournalTofuIsland.h"
#define TOFU_HAS_JOURNAL_ISLAND
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace TofuExchange::Loan
{
    constexpr uint32 NPC_ENTRY = 900080;
    constexpr uint32 TEXT_LOAN = 900079;

    constexpr uint32 SENDER_SHOW = SENDER_FIRST;       // status line and the option on the hub
    constexpr uint32 SENDER_BORROW = SENDER_FIRST + 1; // action = index into AMOUNTS_GOLD
    constexpr uint32 SENDER_REPAY = SENDER_FIRST + 2;
    constexpr uint32 SENDER_BACK = SENDER_FIRST + 3;

    constexpr std::array<uint32, 6> AMOUNTS_GOLD = { 1, 10, 50, 100, 500, 1000 };

    struct Conf
    {
        bool exchangeEnable = false;
        bool enable = false;
        uint32 feePercent = 20;
    };

    struct Debt
    {
        uint32 guid = 0;
        uint32 principal = 0;                          // copper borrowed
        uint32 owed = 0;                               // copper owed at borrowing (principal plus fee)
        uint32 left = 0;                               // copper still to pay
        uint32 takenAt = 0;                            // unix time
    };

    std::mutex sLock;                                  // guards sConf, sDebts, and sPaidOff
    Conf sConf;
    std::unordered_map<uint32, Debt> sDebts;           // key: character GUID counter
    std::unordered_map<uint32, Debt> sPaidOff;         // GUID counter -> the closed loan; its "Paid in Full" mail waits for the next update
    std::atomic<uint32> sRows{ 0 };                    // open loans
    std::atomic<uint32> sPending{ 0 };                 // waiting mails
    std::atomic<bool> sEnabled{ false };

    uint32 Now() { return uint32(GameTime::GetGameTime().count()); }

    Conf GetConf()
    {
        std::lock_guard<std::mutex> guard(sLock);
        return sConf;
    }

    uint32 OwedFor(uint32 principal, uint32 feePercent)
    {
        return uint32(uint64(principal) * (100 + feePercent) / 100);
    }

    // "1,250g 50s", "12g 50s", "1g 25s", "75s", "0c"
    std::string Money(uint64 copper)
    {
        std::string digits = std::to_string(copper / 10000);
        std::string gold;
        int n = 0;
        for (auto it = digits.rbegin(); it != digits.rend(); ++it, ++n)
        {
            if (n && n % 3 == 0)
                gold.insert(gold.begin(), ',');
            gold.insert(gold.begin(), *it);
        }
        uint64 silver = (copper / 100) % 100;
        uint64 cop = copper % 100;
        std::string out;
        if (copper >= 10000)
            out = gold + "g";
        if (silver)
            out += (out.empty() ? "" : " ") + std::to_string(silver) + "s";
        if (cop || out.empty())
            out += (out.empty() ? "" : " ") + std::to_string(cop) + "c";
        return out;
    }

    // Copper still owed, or 0 when the character has no open loan (or loans are off).
    uint32 LeftFor(uint32 guid)
    {
        if (!sRows.load() || !sEnabled.load())
            return 0;
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sDebts.find(guid);
        return it == sDebts.end() ? 0 : it->second.left;
    }

    uint32 Outstanding(uint32 guid)
    {
        if (!sRows.load())
            return 0;
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sDebts.find(guid);
        return it == sDebts.end() ? 0 : it->second.left;
    }

    bool GetDebt(uint32 guid, Debt& out)
    {
        std::lock_guard<std::mutex> guard(sLock);
        auto it = sDebts.find(guid);
        if (it == sDebts.end())
            return false;
        out = it->second;
        return true;
    }

    void Notify(Player* player, std::string const& text)
    {
        ChatHandler(player->GetSession()).SendSysMessage(text);
    }

    void NotifyBlocked(Player* player, uint32 left)
    {
        Notify(player, "You owe Gizzlo " + Money(left) + ". Blackwater Lending forbids mail, trade, the auction house, and guild bank deposits until it is paid.");
    }

    void Whisper(Player* player, Creature* creature, std::string text)
    {
        std::string const token = "$n";
        for (size_t at = text.find(token); at != std::string::npos; at = text.find(token, at))
            text.replace(at, token.size(), player->GetName());
        if (creature)
            creature->Whisper(text, LANG_UNIVERSAL, player);
        else
            Notify(player, "Gizzlo Coinwhistle whispers: " + text);
    }

    void SaveRow(CharacterDatabaseTransaction trans, Debt const& d)
    {
        trans->Append("REPLACE INTO `tofu_exchange_loan` (`guid`, `principal_copper`, `owed_copper`, `left_copper`, `taken_at`) VALUES ({}, {}, {}, {}, {})", d.guid, d.principal, d.owed, d.left, d.takenAt);
    }

    // Removes a loan that reached 0 from memory and the database, and queues its "Paid in Full" mail. Called with sLock held.
    void CloseLocked(Debt const& d)
    {
        sDebts.erase(d.guid);
        sRows = uint32(sDebts.size());
        sPaidOff[d.guid] = d;
        sPending = uint32(sPaidOff.size());
        CharacterDatabase.Execute("DELETE FROM `tofu_exchange_loan` WHERE `guid` = {}", d.guid);
    }

    // Sends the waiting "Paid in Full" mail, if any.
    void FlushMail(Player* player)
    {
        uint32 guid = player->GetGUID().GetCounter();
        Debt paid;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sPaidOff.find(guid);
            if (it == sPaidOff.end())
                return;
            paid = it->second;
            sPaidOff.erase(it);
            sPending = uint32(sPaidOff.size());
        }
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        MailDraft(std::string("Blackwater Lending: Paid in Full"), player->GetName() + ",\n\nThe last of your " + Money(paid.owed) + " is in, and your Blackwater loan is paid in full. Mail, trade, the auction house, and your guild bank are yours again.\n\nNeed another loan? You know where to find me.\n\nYour friend in finance,\nGizzlo").SendMailTo(trans, MailReceiver(player), MailSender(MAIL_CREATURE, NPC_ENTRY), MAIL_CHECK_MASK_NONE, 0);
        CharacterDatabase.CommitTransaction(trans);
    }

    // Tells the Journal's achievements of a payment. It only counts it there, so this is safe inside ModifyMoney.
    void ReportPayment([[maybe_unused]] Player* player, [[maybe_unused]] uint32 copper)
    {
#ifdef TOFU_HAS_JOURNAL_ISLAND
        Journal::Island::OnLoanPayment(player, copper);
#endif
    }

    // OnPlayerMoneyChanged: takes positive amounts for the loan first.
    void Collect(Player* player, int32& amount)
    {
        if (amount <= 0 || !sRows.load() || !sEnabled.load())
            return;
        uint32 guid = player->GetGUID().GetCounter();
        uint32 taken = 0;
        uint32 left = 0;
        bool paidOff = false;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sDebts.find(guid);
            if (it == sDebts.end())
                return;
            Debt& d = it->second;
            taken = std::min<uint32>(uint32(amount), d.left);
            d.left -= taken;
            left = d.left;
            if (!left)
            {
                Debt closed = d;
                CloseLocked(closed);
                paidOff = true;
            }
            else
                CharacterDatabase.Execute("UPDATE `tofu_exchange_loan` SET `left_copper` = {} WHERE `guid` = {}", left, guid);
        }
        amount -= int32(taken);
        ReportPayment(player, taken);

        if (paidOff)
        {
            Notify(player, "Gizzlo takes " + Money(taken) + ", and your Blackwater loan is paid in full!" + (amount > 0 ? " You keep " + Money(uint32(amount)) + "." : ""));
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): loan paid in full from income ({} taken, {} kept).", player->GetName(), guid, Money(taken), Money(uint32(std::max<int32>(amount, 0))));
        }
        else
            Notify(player, "Gizzlo takes " + Money(taken) + " toward your Blackwater loan. " + Money(left) + " left to pay.");
    }

    bool HasPendingCod(Player* player)
    {
        for (Mail const* mail : player->GetMails())
            if (mail && mail->COD && mail->state != MAIL_STATE_DELETED)
                return true;
        return false;
    }

    void ShowPage(Player* player, Creature* creature)
    {
        ClearGossipMenuFor(player);
        Conf conf = GetConf();
        Debt d;
        if (GetDebt(player->GetGUID().GetCounter(), d))
        {
            AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Outstanding: " + Money(d.left) + " of " + Money(d.owed) + ". Term: forever, or until it's paid.", SENDER_SHOW, 0);
            uint32 pay = std::min<uint32>(player->GetMoney(), d.left);
            if (pay)
                AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Here's the rest of the loan (" + Money(pay) + ").", SENDER_REPAY, 0, "Pay Gizzlo " + Money(pay) + " toward your Blackwater loan?", pay, false);
        }
        else
        {
            for (uint32 i = 0; i < AMOUNTS_GOLD.size(); ++i)
            {
                uint32 principal = AMOUNTS_GOLD[i] * 10000;
                uint32 owed = OwedFor(principal, conf.feePercent);
                std::string popup = "Borrow " + Money(principal) + " from the Blackwater Raiders? You will owe " + Money(owed) + ". Until it is paid, all gold you receive goes to the loan, and you cannot use mail, trade, or the auction house, or put gold in a guild bank.";
                AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Borrow " + Money(principal) + " now; owe " + Money(owed) + " later.", SENDER_BORROW, i, popup, 0, false);
            }
        }
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, "Back", SENDER_BACK, 0);
        SendGossipMenuFor(player, TEXT_LOAN, creature);
    }

    void Borrow(Player* player, Creature* creature, uint32 index)
    {
        if (index >= AMOUNTS_GOLD.size())
            return;
        uint32 guid = player->GetGUID().GetCounter();
        Debt existing;
        if (GetDebt(guid, existing))
            return;

        uint32 principal = AMOUNTS_GOLD[index] * 10000;
        if (HasPendingCod(player))
        {
            Whisper(player, creature, "Not while a cash-on-delivery package is waiting in your mailbox, friend. Deal with that first.");
            return;
        }
        if (uint64(player->GetMoney()) + principal > MAX_MONEY_AMOUNT)
        {
            Whisper(player, creature, "Your purse can't hold another " + Money(principal) + ", friend. The Raiders don't lend gold you'd only drop on the floor.");
            return;
        }

        Debt d;
        d.guid = guid;
        d.principal = principal;
        d.owed = OwedFor(principal, GetConf().feePercent);
        d.left = d.owed;
        d.takenAt = Now();

        // The gold is paid before the loan is recorded, so the collection hook does not take it straight back.
        player->ModifyMoney(int32(principal));
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveGoldToDB(trans);
        SaveRow(trans, d);
        CharacterDatabase.CommitTransaction(trans);
        {
            std::lock_guard<std::mutex> guard(sLock);
            sDebts[guid] = d;
            sRows = uint32(sDebts.size());
        }
        Whisper(player, creature, "Pleasure doing business, $n! You owe the Raiders " + Money(d.owed) + ". Every copper that comes your way comes to me until it's paid.");
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): loan of {} taken, owes {}.", player->GetName(), guid, Money(principal), Money(d.owed));
#ifdef TOFU_HAS_JOURNAL_ISLAND
        Journal::Island::OnLoanTaken(player);
#endif
    }

    void Repay(Player* player, Creature* creature)
    {
        uint32 guid = player->GetGUID().GetCounter();
        uint32 pay = 0;
        uint32 left = 0;
        Debt d;
        {
            std::lock_guard<std::mutex> guard(sLock);
            auto it = sDebts.find(guid);
            if (it == sDebts.end())
                return;
            pay = std::min<uint32>(player->GetMoney(), it->second.left);
            if (!pay)
                return;
            it->second.left -= pay;
            left = it->second.left;
            d = it->second;
            if (!left)
                CloseLocked(d);
        }
        // Taking gold is a negative amount, which the collection hook ignores.
        player->ModifyMoney(-int32(pay));
        ReportPayment(player, pay);
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        player->SaveGoldToDB(trans);
        if (left)
            SaveRow(trans, d);
        CharacterDatabase.CommitTransaction(trans);

        if (left)
        {
            Whisper(player, creature, "Much obliged, $n. " + Money(left) + " left to pay.");
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): paid {} toward the loan at Gizzlo, {} left.", player->GetName(), guid, Money(pay), Money(left));
        }
        else
        {
            Whisper(player, creature, "Paid in full! A pleasure, $n. Mail, trade, and the auction house are yours again.");
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): loan paid in full at Gizzlo ({} paid).", player->GetName(), guid, Money(pay));
        }
    }

    void LoadConf()
    {
        Conf conf;
        conf.exchangeEnable = sConfigMgr->GetOption<bool>("TofuExchange.Enable", false);
        conf.enable = sConfigMgr->GetOption<bool>("TofuExchange.Loan.Enable", false);
        conf.feePercent = sConfigMgr->GetOption<uint32>("TofuExchange.Loan.FeePercent", 20);
        if (conf.feePercent > 1000)
        {
            LOG_ERROR("module", "mod-tofu-exchange: TofuExchange.Loan.FeePercent {} is above 1000; using 20.", conf.feePercent);
            conf.feePercent = 20;
        }
        {
            std::lock_guard<std::mutex> guard(sLock);
            sConf = conf;
        }
        sEnabled = conf.exchangeEnable && conf.enable;
        LOG_INFO("module", "mod-tofu-exchange: blackwater lending {} (fee {}%).", sEnabled.load() ? "enabled" : "disabled", conf.feePercent);
    }

    void LoadDebts()
    {
        CharacterDatabase.DirectExecute("DELETE l FROM `tofu_exchange_loan` l LEFT JOIN `characters` c ON c.`guid` = l.`guid` WHERE c.`guid` IS NULL");
        std::unordered_map<uint32, Debt> loaded;
        if (QueryResult result = CharacterDatabase.Query("SELECT `guid`, `principal_copper`, `owed_copper`, `left_copper`, `taken_at` FROM `tofu_exchange_loan` WHERE `left_copper` > 0"))
        {
            do
            {
                Field* fields = result->Fetch();
                Debt d;
                d.guid = fields[0].Get<uint32>();
                d.principal = fields[1].Get<uint32>();
                d.owed = fields[2].Get<uint32>();
                d.left = fields[3].Get<uint32>();
                d.takenAt = fields[4].Get<uint32>();
                loaded.emplace(d.guid, d);
            } while (result->NextRow());
        }
        std::lock_guard<std::mutex> guard(sLock);
        sDebts = std::move(loaded);
        sRows = uint32(sDebts.size());
        LOG_INFO("module", "mod-tofu-exchange: loaded {} open blackwater loan(s).", sDebts.size());
    }

    void Forget(CharacterDatabaseTransaction trans, uint32 guid)
    {
        trans->Append("DELETE FROM `tofu_exchange_loan` WHERE `guid` = {}", guid);
        std::lock_guard<std::mutex> guard(sLock);
        sDebts.erase(guid);
        sRows = uint32(sDebts.size());
        sPaidOff.erase(guid);
        sPending = uint32(sPaidOff.size());
    }

    void AddHubOption(Player* player)
    {
        if (sEnabled.load())
            AddGossipItemFor(player, GOSSIP_ICON_MONEY_BAG, "Blackwater Lending", SENDER_SHOW, 0);
    }

    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 action)
    {
        if (sender < SENDER_FIRST || sender > SENDER_LAST || sender == SENDER_BACK || !sEnabled.load())
            return false;
        switch (sender)
        {
            case SENDER_BORROW:
                Borrow(player, creature, action);
                break;
            case SENDER_REPAY:
                Repay(player, creature);
                break;
            default:
                break;
        }
        ShowPage(player, creature);
        return true;
    }
}

using namespace TofuExchange::Loan;

class TofuExchangeLoanPlayer : public PlayerScript
{
public:
    TofuExchangeLoanPlayer() : PlayerScript("TofuExchangeLoanPlayer", { PLAYERHOOK_ON_MONEY_CHANGED, PLAYERHOOK_CAN_SEND_MAIL, PLAYERHOOK_CAN_INIT_TRADE, PLAYERHOOK_CAN_PLACE_AUCTION_BID, PLAYERHOOK_ON_DELETE_FROM_DB, PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_LOGOUT }) { }

    void OnPlayerMoneyChanged(Player* player, int32& amount) override
    {
        if (player)
            Collect(player, amount);
    }

    bool OnPlayerCanSendMail(Player* player, ObjectGuid receiverGuid, ObjectGuid /*mailbox*/, std::string& /*subject*/, std::string& /*body*/, uint32 /*money*/, uint32 COD, Item* /*item*/) override
    {
        if (!player || !sRows.load())
            return true;
        if (uint32 left = LeftFor(player->GetGUID().GetCounter()))
        {
            NotifyBlocked(player, left);
            return false;
        }
        if (COD && receiverGuid.IsPlayer() && LeftFor(receiverGuid.GetCounter()))
        {
            Notify(player, "The recipient owes Gizzlo Coinwhistle. Cash-on-delivery mail to them is refused until their Blackwater loan is paid.");
            return false;
        }
        return true;
    }

    bool OnPlayerCanInitTrade(Player* player, Player* target) override
    {
        if (!player || !sRows.load())
            return true;
        if (uint32 left = LeftFor(player->GetGUID().GetCounter()))
        {
            NotifyBlocked(player, left);
            return false;
        }
        if (target && LeftFor(target->GetGUID().GetCounter()))
        {
            Notify(player, target->GetName() + " owes Gizzlo Coinwhistle and cannot trade until their Blackwater loan is paid.");
            return false;
        }
        return true;
    }

    bool OnPlayerCanPlaceAuctionBid(Player* player, AuctionEntry* /*auction*/) override
    {
        if (!player || !sRows.load())
            return true;
        if (uint32 left = LeftFor(player->GetGUID().GetCounter()))
        {
            NotifyBlocked(player, left);
            return false;
        }
        return true;
    }

    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        Forget(trans, guid);
    }

    void OnPlayerUpdate(Player* player, uint32 /*diff*/) override
    {
        if (player && sPending.load() && player->IsInWorld())
            FlushMail(player);
    }

    // The core calls this after the logout save; the mail is written to the database, so it is still delivered.
    void OnPlayerLogout(Player* player) override
    {
        if (player && sPending.load())
            FlushMail(player);
    }
};

class TofuExchangeLoanMisc : public MiscScript
{
public:
    TofuExchangeLoanMisc() : MiscScript("TofuExchangeLoanMisc", { MISCHOOK_CAN_SEND_AUCTIONHELLO }) { }

    bool CanSendAuctionHello(WorldSession const* session, ObjectGuid /*guid*/, Creature* /*creature*/) override
    {
        if (!session || !sRows.load())
            return true;
        Player* player = session->GetPlayer();
        if (!player)
            return true;
        if (uint32 left = LeftFor(player->GetGUID().GetCounter()))
        {
            NotifyBlocked(player, left);
            return false;
        }
        return true;
    }
};

class TofuExchangeLoanGuild : public GuildScript
{
public:
    TofuExchangeLoanGuild() : GuildScript("TofuExchangeLoanGuild", { GUILDHOOK_ON_MEMBER_DEPOSIT_MONEY }) { }

    // Runs before the transfer; with the amount at 0 nothing moves.
    void OnMemberDepositMoney(Guild* /*guild*/, Player* player, uint32& amount) override
    {
        if (!player || !sRows.load())
            return;
        if (uint32 left = LeftFor(player->GetGUID().GetCounter()))
        {
            amount = 0;
            NotifyBlocked(player, left);
        }
    }
};

class TofuExchangeLoanWorld : public WorldScript
{
public:
    TofuExchangeLoanWorld() : WorldScript("TofuExchangeLoanWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        LoadConf();
    }

    void OnStartup() override
    {
        LoadDebts();
    }
};

void AddSC_tofu_exchange_loan()
{
    new TofuExchangeLoanPlayer();
    new TofuExchangeLoanMisc();
    new TofuExchangeLoanGuild();
    new TofuExchangeLoanWorld();
}
