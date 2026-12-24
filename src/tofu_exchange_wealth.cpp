/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): Guild Wealth Info, the numbers behind the TofuWealth client addon's window on the guild bank frame.
 *
 * Request: the addon sends ".tofuwealth hello" or ".tofuwealth get" on the core's addon command channel (prefix "AzerothCore"). Chat is handled on the world thread (CMSG_MESSAGECHAT is PROCESS_THREADUNSAFE), and the command only queues the request.
 * Answer: hidden addon whispers to the player himself, prefix "TofuWealth", one row per message (at most MAX_MESSAGE bytes with the prefix). "hello" gets "ON" while the feature is on and nothing while it is off, so the addon hides its button when no answer comes.
 * Snapshot: WorldScript::OnUpdate runs after MapMgr::Update has waited for every map thread, so no player is being updated while it reads them. For the requester's guild it starts async queries for what only the database has (offline members, the guild bank's items, account names and GM levels, Jamba keep amounts), then, when all are in, reads online members, auctions, and the guild bank's gold from memory (online members' memory wins over their rows) and sends the rows. A guild's snapshot is reused for CACHE_SECONDS; a player may ask once every PLAYER_COOLDOWN_SECONDS.
 * Who counts: every character on the guild roster, online or offline, except characters on accounts with GM access (account_access gmlevel above 0 for this realm or all realms, or an online session above player security). Accounts whose name contains "denq" are shown as their first letter and the digits at the end of the name.
 *
 * Rows (fields separated by single spaces; names never hold spaces):
 *   S <id> <asOf> <members> <bankGold> <bankGoods> <bankNotes> <bankCerts>   start of a snapshot
 *   C <id> <name> <account> <gold> <keep> <goods> <notes> <certs> <auctions> <aucStored> <aucProjected> <letters> <mailGold> <debt>   one per counted character; keep is -1 when the character has no enabled Jamba keep; debt is the Blackwater loan still owed
 *   B <id> <name> <term> <face> <ev> <secondsLeft>   one per unmatured bond (name "-" for the guild bank)
 *   M <id> <name> <product> <due> <secondsLeft> <renews>   one per membership (Club::Subscriptions); product 1 Repair Rebate Club, 2 Spirit Express; due is the next weekly payment, 0 when canceled; secondsLeft 0 = the week ended while offline, renews at the next login; renews 1 or 0
 *   E <id> <rows> <memberships>   end; rows counts the C and B rows, memberships the M rows
 *   WAIT <seconds>, NOGUILD   refusals
 * All amounts are copper.
 */

#include "tofu_exchange.h"
#include "tofu_exchange_loan.h"
#include "tofu_exchange_membership.h"
#include "tofu_exchange_notes.h"

#include "AuctionHouseMgr.h"
#include "Bag.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Guild.h"
#include "GuildMgr.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Realm.h"
#include "ScriptMgr.h"
#include "World.h"
#include "WorldScript.h"
#include "WorldSession.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;

namespace TofuExchange::Wealth
{
    constexpr char const* PREFIX = "TofuWealth";
    constexpr std::size_t MAX_MESSAGE = 250;           // prefix, tab, and text; the 3.3.5a client caps addon messages at 255 bytes
    constexpr uint32 CACHE_SECONDS = 10;
    constexpr uint32 PLAYER_COOLDOWN_SECONDS = 5;

    struct Request
    {
        uint32 guildId = 0;
        ObjectGuid player;
    };

    // Per character totals (copper).
    struct CharTotals
    {
        uint64 gold = 0;
        uint64 goods = 0;                              // gray items at vendor price
        uint64 notes = 0;                              // Steamwheedle Doubloons at face
        uint64 certs = 0;                              // matured, defaulted, and worthless bond certificates at vendor price
        uint32 auctions = 0;
        uint64 aucStored = 0;
        uint64 aucProjected = 0;
        uint32 letters = 0;
        uint64 mailGold = 0;
        uint64 debt = 0;                               // Blackwater loan still owed
    };

    struct BondRow
    {
        std::string name;
        uint32 term = 0;
        uint64 face = 0;
        uint64 ev = 0;
        uint32 secondsLeft = 0;
    };

    struct OfflineItem
    {
        uint32 owner = 0;                              // 0 for the guild bank
        uint32 entry = 0;
        uint32 count = 0;
        int64 duration = 0;
        uint32 where = 0;                              // 0 bags and bank, 1 mail, 2 guild bank
    };

    struct Member
    {
        uint32 guid = 0;
        uint32 account = 0;
        std::string name;
    };

    // One snapshot being built. Lives on the world thread only (its callbacks run in sProcessor, inside OnUpdate).
    struct Job
    {
        uint32 guildId = 0;
        std::vector<Member> members;
        std::vector<ObjectGuid> requesters;
        uint32 waiting = 0;

        std::unordered_map<uint32, uint64> money;      // offline gold by guid
        std::unordered_map<uint32, uint32> logoutTime; // by guid
        std::unordered_map<uint32, uint8> level;       // by guid
        std::vector<OfflineItem> items;
        std::unordered_map<uint32, std::pair<uint32, uint64>> mail;   // guid: letters, gold
        std::unordered_map<uint32, int64> keep;        // guid: keep copper (enabled rows only)
        std::unordered_map<uint32, std::string> accountName;
        std::unordered_set<uint32> gmAccounts;
    };

    struct Cache
    {
        time_t at = 0;
        std::vector<std::string> rows;
    };

    std::atomic<bool> sEnabled{ false };
    std::atomic<bool> sKeepTable{ false };             // acore_characters.tofu_autoalt_gold_keep exists (mod-autonomous-altbots)

    std::mutex sQueueLock;                             // guards sQueue and sLastAsk
    std::vector<Request> sQueue;
    std::unordered_map<uint32, time_t> sLastAsk;       // player guid: last accepted "get"

    // World thread only.
    QueryCallbackProcessor sProcessor;
    std::unordered_map<uint32, std::shared_ptr<Job>> sJobs;   // by guild id, one in flight per guild
    std::unordered_map<uint32, Cache> sCache;          // by guild id
    uint32 sSnapshotId = 0;

    void Send(Player* player, std::string const& text)
    {
        WorldSession* session = player ? player->GetSession() : nullptr;
        if (!session || session->IsSocketClosed())     // bots have no socket
            return;
        std::string message = std::string(PREFIX) + "\t" + text;
        if (message.size() > MAX_MESSAGE)
            message.resize(MAX_MESSAGE);
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, player, player, message);
        session->SendPacket(&data);
    }

    std::string DisplayAccount(std::string const& username)
    {
        std::string lower = username;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (lower.find("denq") == std::string::npos || username.empty())
            return username;
        std::size_t digits = username.size();
        while (digits > 1 && std::isdigit(static_cast<unsigned char>(username[digits - 1])))
            --digits;
        return username.substr(0, 1) + username.substr(digits);
    }

    // Vendor price of the auction house's cut, as AuctionEntry::GetAuctionCut computes it for a sale at this price.
    uint64 Cut(AuctionEntry const* auction, uint32 price)
    {
        if (!auction->auctionHouseEntry)
            return 0;
        int32 cut = int32(CalculatePct(price, auction->auctionHouseEntry->cutPercent) * sWorld->getRate(RATE_AUCTION_CUT));
        return uint64(std::max(cut, 0));
    }

    // Expected value of one unmatured bond: the conf odds times its three possible results' vendor prices.
    uint64 ExpectedValue(uint32 term, uint32 amount)
    {
        uint32 full = 0, def = 0;
        BondOdds(term, full, def);
        uint32 worthless = full + def >= 100 ? 0 : 100 - full - def;
        auto sell = [](uint32 entry) -> uint64
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
            return proto ? proto->SellPrice : 0;
        };
        uint64 sum = full * sell(MaturedEntry(term, amount)) + def * sell(DefaultedEntry(term, amount)) + worthless * sell(WORTHLESS_FIRST + term);
        return sum / 100;
    }

    // Adds one stack to a character's (or the guild bank's) totals; unmatured bonds go to bonds instead.
    void AddItem(uint32 entry, uint32 count, uint32 secondsLeft, std::string const& holder, CharTotals& totals, std::vector<BondRow>& bonds)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
        if (!proto || !count)
            return;
        uint32 term = 0, amount = 0;
        if (DecodeUnmatured(entry, term, amount))
        {
            for (uint32 i = 0; i < count; ++i)
                bonds.push_back({ holder, term, uint64(std::max<int32>(proto->BuyPrice, 0)), ExpectedValue(term, amount), secondsLeft });
            return;
        }
        if (entry >= BOND_ITEM_FIRST && entry <= BOND_ITEM_LAST)
        {
            totals.certs += uint64(proto->SellPrice) * count;
            return;
        }
        if (Notes::IsNote(entry))
        {
            totals.notes += uint64(std::max<int32>(proto->BuyPrice, 0)) * count;
            return;
        }
        if (proto->Quality == ITEM_QUALITY_POOR)
            totals.goods += uint64(proto->SellPrice) * count;
    }

    void AddLiveItem(Item* item, std::string const& holder, CharTotals& totals, std::vector<BondRow>& bonds)
    {
        if (item)
            AddItem(item->GetEntry(), item->GetCount(), item->GetUInt32Value(ITEM_FIELD_DURATION), holder, totals, bonds);
    }

    // An online member, from memory: gold, bags, bank, and mail. World thread, maps idle.
    void ReadOnline(Player* player, std::string const& name, CharTotals& totals, std::vector<BondRow>& bonds)
    {
        totals.gold = player->GetMoney();
        for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
            AddLiveItem(player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), name, totals, bonds);
        for (uint8 slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
            AddLiveItem(player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot), name, totals, bonds);
        auto readBag = [&](uint8 bagSlot)
        {
            if (Bag* bag = player->GetBagByPos(bagSlot))
                for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                    AddLiveItem(bag->GetItemByPos(uint8(j)), name, totals, bonds);
        };
        for (uint8 slot = INVENTORY_SLOT_BAG_START; slot < INVENTORY_SLOT_BAG_END; ++slot)
            readBag(slot);
        for (uint8 slot = BANK_SLOT_BAG_START; slot < BANK_SLOT_BAG_END; ++slot)
            readBag(slot);

        for (Mail const* mail : player->GetMails())
        {
            if (!mail || mail->state == MAIL_STATE_DELETED)
                continue;
            if (mail->money)
            {
                ++totals.letters;
                totals.mailGold += mail->money;
            }
            for (MailItemInfo const& info : mail->items)
                AddLiveItem(player->GetMItem(info.item_guid), name, totals, bonds);
        }
    }

    std::string InList(std::vector<uint32> const& ids)
    {
        if (ids.empty())
            return "0";
        std::string out;
        for (uint32 id : ids)
        {
            if (!out.empty())
                out += ",";
            out += std::to_string(id);
        }
        return out;
    }

    void SendRows(Player* player, std::vector<std::string> const& rows)
    {
        for (std::string const& row : rows)
            Send(player, row);
    }

    void Finish(std::shared_ptr<Job> const& job)
    {
        sJobs.erase(job->guildId);
        Guild* guild = sGuildMgr->GetGuildById(job->guildId);
        if (!guild)
        {
            for (ObjectGuid const& guid : job->requesters)
                if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
                    Send(player, "NOGUILD");
            return;
        }

        time_t now = GameTime::GetGameTime().count();
        uint32 id = ++sSnapshotId;
        std::string sid = std::to_string(id);

        std::unordered_map<uint32, CharTotals> totals;
        std::unordered_map<uint32, std::string> nameOf;
        std::vector<BondRow> bonds;
        std::unordered_set<uint32> counted;            // guids of counted characters
        std::unordered_set<uint32> online;
        std::vector<std::string> memberships;          // M rows

        for (Member const& member : job->members)
        {
            Player* player = ObjectAccessor::FindPlayerByLowGUID(member.guid);
            if (job->gmAccounts.count(member.account))
                continue;
            if (player && player->GetSession() && player->GetSession()->GetSecurity() > SEC_PLAYER)
                continue;
            counted.insert(member.guid);
            nameOf[member.guid] = member.name;
            CharTotals& t = totals[member.guid];
            t.debt = Loan::Outstanding(member.guid);
            auto level = job->level.find(member.guid);
            for (Club::Subscription const& sub : Club::Subscriptions(member.guid, player ? player->GetLevel() : level != job->level.end() ? level->second : uint8(1)))
                memberships.push_back("M " + sid + " " + member.name + " " + std::to_string(sub.product) + " " + std::to_string(sub.due) + " " + std::to_string(sub.secondsLeft) + " " + (sub.renews ? "1" : "0"));
            if (player)
            {
                online.insert(member.guid);
                ReadOnline(player, member.name, t, bonds);
                continue;
            }
            auto money = job->money.find(member.guid);
            t.gold = money != job->money.end() ? money->second : 0;
            auto mail = job->mail.find(member.guid);
            if (mail != job->mail.end())
            {
                t.letters = mail->second.first;
                t.mailGold = mail->second.second;
            }
        }

        // Offline members' items, and the guild bank's.
        CharTotals bank;
        bank.gold = guild->GetTotalBankMoney();
        for (OfflineItem const& item : job->items)
        {
            if (item.where == 2)
            {
                AddItem(item.entry, item.count, 0, "-", bank, bonds);
                continue;
            }
            if (!counted.count(item.owner) || online.count(item.owner))
                continue;
            // Real-time duration: what was left at logout minus the seconds since then.
            uint32 left = 0;
            if (item.duration > 0)
            {
                auto logout = job->logoutTime.find(item.owner);
                int64 since = logout != job->logoutTime.end() ? int64(now) - int64(logout->second) : 0;
                left = item.duration > since ? uint32(item.duration - std::max<int64>(since, 0)) : 0;
            }
            AddItem(item.entry, item.count, left, nameOf[item.owner], totals[item.owner], bonds);
        }

        // Auctions, from memory: what each counted character has listed in any of the three houses. With AllowTwoSide.Interaction.Auction on, the core returns the one shared (neutral) house for all three IDs, so each house object is read once.
        std::unordered_set<AuctionHouseObject*> housesRead;
        for (AuctionHouseId house : { AuctionHouseId::Alliance, AuctionHouseId::Horde, AuctionHouseId::Neutral })
        {
            AuctionHouseObject* map = sAuctionMgr->GetAuctionsMapByHouseId(house);
            if (!map || !housesRead.insert(map).second)
                continue;
            for (auto const& pair : map->GetAuctions())
            {
                AuctionEntry const* auction = pair.second;
                if (!auction)
                    continue;
                uint32 owner = auction->owner.GetCounter();
                if (!counted.count(owner))
                    continue;
                CharTotals& t = totals[owner];
                ++t.auctions;
                if (auction->bidder && auction->bid)
                    t.aucStored += auction->bid - Cut(auction, auction->bid);
                uint32 projected = auction->buyout ? auction->buyout : (auction->bid ? auction->bid : auction->startbid);
                t.aucProjected += projected - std::min<uint64>(projected, Cut(auction, projected));
            }
        }

        std::vector<std::string> rows;
        rows.push_back("S " + sid + " " + std::to_string(now) + " " + std::to_string(counted.size()) + " " + std::to_string(bank.gold) + " " + std::to_string(bank.goods) + " " + std::to_string(bank.notes) + " " + std::to_string(bank.certs));
        uint32 count = 0;
        for (Member const& member : job->members)
        {
            if (!counted.count(member.guid))
                continue;
            CharTotals const& t = totals[member.guid];
            auto account = job->accountName.find(member.account);
            std::string accountName = account != job->accountName.end() ? DisplayAccount(account->second) : "?";
            if (accountName.empty())
                accountName = "?";
            auto keep = job->keep.find(member.guid);
            std::string keepText = keep != job->keep.end() ? std::to_string(keep->second) : "-1";
            rows.push_back("C " + sid + " " + member.name + " " + accountName + " " + std::to_string(t.gold) + " " + keepText + " " + std::to_string(t.goods) + " " + std::to_string(t.notes) + " " + std::to_string(t.certs) + " " + std::to_string(t.auctions) + " " + std::to_string(t.aucStored) + " " + std::to_string(t.aucProjected) + " " + std::to_string(t.letters) + " " + std::to_string(t.mailGold) + " " + std::to_string(t.debt));
            ++count;
        }
        for (BondRow const& bond : bonds)
        {
            rows.push_back("B " + sid + " " + bond.name + " " + std::to_string(bond.term) + " " + std::to_string(bond.face) + " " + std::to_string(bond.ev) + " " + std::to_string(bond.secondsLeft));
            ++count;
        }
        rows.insert(rows.end(), memberships.begin(), memberships.end());
        rows.push_back("E " + sid + " " + std::to_string(count) + " " + std::to_string(memberships.size()));

        sCache[job->guildId] = { now, rows };
        for (ObjectGuid const& guid : job->requesters)
            if (Player* player = ObjectAccessor::FindConnectedPlayer(guid))
                SendRows(player, rows);
        LOG_DEBUG("module", "mod-tofu-exchange: guild wealth snapshot {} for guild {}: {} characters, {} bonds, {} memberships, {} requester(s).", id, job->guildId, counted.size(), bonds.size(), memberships.size(), job->requesters.size());
    }

    void Done(std::shared_ptr<Job> const& job)
    {
        if (job->waiting && --job->waiting == 0)
            Finish(job);
    }

    void StartJob(uint32 guildId, ObjectGuid requester)
    {
        Guild* guild = sGuildMgr->GetGuildById(guildId);
        if (!guild)
        {
            if (Player* player = ObjectAccessor::FindConnectedPlayer(requester))
                Send(player, "NOGUILD");
            return;
        }

        auto job = std::make_shared<Job>();
        job->guildId = guildId;
        job->requesters.push_back(requester);
        std::vector<uint32> guids;
        std::unordered_set<uint32> accountSet;
        for (auto const& pair : guild->GetUnorderedMembers())
        {
            Guild::Member const& member = pair.second;
            uint32 guid = member.GetGUID().GetCounter();
            job->members.push_back({ guid, member.GetAccountId(), member.GetName() });
            guids.push_back(guid);
            accountSet.insert(member.GetAccountId());
        }
        std::vector<uint32> accounts(accountSet.begin(), accountSet.end());
        std::string list = InList(guids);
        sJobs[guildId] = job;

        job->waiting = sKeepTable ? 5 : 4;

        std::string chars = "SELECT CAST(guid AS UNSIGNED) AS g, CAST(money AS UNSIGNED) AS m, CAST(logout_time AS UNSIGNED) AS t, CAST(level AS UNSIGNED) AS l FROM characters WHERE guid IN (" + list + ")";
        sProcessor.AddCallback(CharacterDatabase.AsyncQuery(chars).WithCallback([job](QueryResult result)
        {
            if (result)
                do
                {
                    Field* f = result->Fetch();
                    uint32 guid = uint32(f[0].Get<uint64>());
                    job->money[guid] = f[1].Get<uint64>();
                    job->logoutTime[guid] = uint32(f[2].Get<uint64>());
                    job->level[guid] = uint8(f[3].Get<uint64>());
                } while (result->NextRow());
            Done(job);
        }));

        // Bags and bank (not equipped items, not the bag containers, not the keyring or currency), mail attachments, and the guild bank.
        std::string items =
            "SELECT CAST(ci.guid AS UNSIGNED) AS o, CAST(ii.itemEntry AS UNSIGNED) AS e, CAST(ii.count AS UNSIGNED) AS c, CAST(ii.duration AS SIGNED) AS d, CAST(0 AS UNSIGNED) AS w FROM character_inventory ci JOIN item_instance ii ON ii.guid = ci.item WHERE ci.guid IN (" + list + ") AND NOT (ci.bag = 0 AND (ci.slot < 23 OR ci.slot >= 67))"
            " UNION ALL SELECT CAST(mi.receiver AS UNSIGNED), CAST(ii.itemEntry AS UNSIGNED), CAST(ii.count AS UNSIGNED), CAST(ii.duration AS SIGNED), CAST(1 AS UNSIGNED) FROM mail_items mi JOIN item_instance ii ON ii.guid = mi.item_guid WHERE mi.receiver IN (" + list + ")"
            " UNION ALL SELECT CAST(0 AS UNSIGNED), CAST(ii.itemEntry AS UNSIGNED), CAST(ii.count AS UNSIGNED), CAST(ii.duration AS SIGNED), CAST(2 AS UNSIGNED) FROM guild_bank_item g JOIN item_instance ii ON ii.guid = g.item_guid WHERE g.guildid = " + std::to_string(guildId);
        sProcessor.AddCallback(CharacterDatabase.AsyncQuery(items).WithCallback([job](QueryResult result)
        {
            if (result)
                do
                {
                    Field* f = result->Fetch();
                    job->items.push_back({ uint32(f[0].Get<uint64>()), uint32(f[1].Get<uint64>()), uint32(f[2].Get<uint64>()), f[3].Get<int64>(), uint32(f[4].Get<uint64>()) });
                } while (result->NextRow());
            Done(job);
        }));

        // Gold attached to mail not yet taken (cash-on-delivery charges are not money).
        std::string mail = "SELECT CAST(receiver AS UNSIGNED) AS r, CAST(COUNT(*) AS UNSIGNED) AS n, CAST(SUM(money) AS UNSIGNED) AS m FROM mail WHERE receiver IN (" + list + ") AND money > 0 GROUP BY receiver";
        sProcessor.AddCallback(CharacterDatabase.AsyncQuery(mail).WithCallback([job](QueryResult result)
        {
            if (result)
                do
                {
                    Field* f = result->Fetch();
                    job->mail[uint32(f[0].Get<uint64>())] = { uint32(f[1].Get<uint64>()), f[2].Get<uint64>() };
                } while (result->NextRow());
            Done(job);
        }));

        if (sKeepTable)
        {
            std::string keep = "SELECT CAST(guid AS UNSIGNED) AS g, CAST(keep_copper AS UNSIGNED) AS k FROM tofu_autoalt_gold_keep WHERE enabled <> 0 AND guid IN (" + list + ")";
            sProcessor.AddCallback(CharacterDatabase.AsyncQuery(keep).WithCallback([job](QueryResult result)
            {
                if (result)
                    do
                    {
                        Field* f = result->Fetch();
                        job->keep[uint32(f[0].Get<uint64>())] = int64(f[1].Get<uint64>());
                    } while (result->NextRow());
                Done(job);
            }));
        }

        std::string auth = "SELECT CAST(a.id AS UNSIGNED) AS i, a.username AS u, CAST(IFNULL((SELECT MAX(aa.gmlevel) FROM account_access aa WHERE aa.id = a.id AND aa.RealmID IN (-1, " + std::to_string(realm.Id.Realm) + ")), 0) AS UNSIGNED) AS l FROM account a WHERE a.id IN (" + InList(accounts) + ")";
        sProcessor.AddCallback(LoginDatabase.AsyncQuery(auth).WithCallback([job](QueryResult result)
        {
            if (result)
                do
                {
                    Field* f = result->Fetch();
                    uint32 account = uint32(f[0].Get<uint64>());
                    job->accountName[account] = f[1].Get<std::string>();
                    if (f[2].Get<uint64>() > 0)
                        job->gmAccounts.insert(account);
                } while (result->NextRow());
            Done(job);
        }));
    }

    // World thread, after the map threads.
    void Update()
    {
        sProcessor.ProcessReadyCallbacks();

        std::vector<Request> queue;
        {
            std::lock_guard<std::mutex> guard(sQueueLock);
            queue.swap(sQueue);
        }
        if (queue.empty())
            return;

        time_t now = GameTime::GetGameTime().count();
        for (Request const& request : queue)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(request.player);
            if (!player)
                continue;
            auto cache = sCache.find(request.guildId);
            if (cache != sCache.end() && now - cache->second.at < time_t(CACHE_SECONDS))
            {
                SendRows(player, cache->second.rows);
                continue;
            }
            auto job = sJobs.find(request.guildId);
            if (job != sJobs.end())
            {
                job->second->requesters.push_back(request.player);
                continue;
            }
            StartJob(request.guildId, request.player);
        }
    }

    void LoadConf()
    {
        bool enabled = sConfigMgr->GetOption<bool>("TofuExchange.Enable", false) && sConfigMgr->GetOption<bool>("TofuExchange.WealthInfo.Enable", false);
        sEnabled = enabled;
        LOG_INFO("module", "mod-tofu-exchange: guild wealth info {}.", enabled ? "enabled" : "disabled");
    }

    void CheckKeepTable()
    {
        bool found = false;
        if (QueryResult result = CharacterDatabase.Query("SELECT CAST(COUNT(*) AS UNSIGNED) AS n FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'tofu_autoalt_gold_keep'"))
            found = result->Fetch()[0].Get<uint64>() > 0;
        sKeepTable = found;
        LOG_INFO("module", "mod-tofu-exchange: guild wealth info reads Jamba keep amounts: {}.", found ? "yes (tofu_autoalt_gold_keep)" : "no (tofu_autoalt_gold_keep not found; shown as off)");
    }

    bool Handle(ChatHandler* handler, Optional<std::string> arg)
    {
        if (!sEnabled)
            return true;                               // silent: the addon hides its button when "hello" gets no answer
        WorldSession* session = handler->GetSession();
        Player* player = session ? session->GetPlayer() : nullptr;
        if (!player)
            return true;
        std::string what = arg ? *arg : "get";
        if (what == "hello")
        {
            Send(player, "ON");
            return true;
        }
        uint32 guildId = player->GetGuildId();
        if (!guildId)
        {
            Send(player, "NOGUILD");
            return true;
        }
        time_t now = GameTime::GetGameTime().count();
        uint32 guid = player->GetGUID().GetCounter();
        std::lock_guard<std::mutex> guard(sQueueLock);
        auto last = sLastAsk.find(guid);
        if (last != sLastAsk.end() && now - last->second < time_t(PLAYER_COOLDOWN_SECONDS))
        {
            Send(player, "WAIT " + std::to_string(PLAYER_COOLDOWN_SECONDS - uint32(now - last->second)));
            return true;
        }
        sLastAsk[guid] = now;
        sQueue.push_back({ guildId, player->GetGUID() });
        return true;
    }
}

class TofuExchangeWealthCommands : public CommandScript
{
public:
    TofuExchangeWealthCommands() : CommandScript("TofuExchangeWealthCommands") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable commandTable =
        {
            { "tofuwealth", TofuExchange::Wealth::Handle, SEC_PLAYER, Console::No }
        };
        return commandTable;
    }
};

class TofuExchangeWealthWorld : public WorldScript
{
public:
    TofuExchangeWealthWorld() : WorldScript("TofuExchangeWealthWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP, WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        TofuExchange::Wealth::LoadConf();
    }

    void OnStartup() override
    {
        TofuExchange::Wealth::CheckKeepTable();
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        TofuExchange::Wealth::Update();
    }
};

void AddSC_tofu_exchange_wealth()
{
    new TofuExchangeWealthCommands();
    new TofuExchangeWealthWorld();
}
