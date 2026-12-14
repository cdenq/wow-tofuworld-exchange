/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): the spirit healer side of Steamwheedle Afterlife Assurance (the membership itself, product 2, is in tofu_exchange_membership.cpp).
 *
 * Every creature with the spirit healer npcflag (stock 6491, 29259, and any other) gets, for a released ghost whose Afterlife Assurance period runs and who has a corpse outside a battleground or arena, its own stock menu rebuilt (Player::PrepareGossipMenu with the creature's gossip menu, so the stock "Return me to life." stays) plus one option, sent with the member greeting npc_text 900082 in place of the stock text. Everyone else, and every select that is not ours, goes to the core unchanged (AllCreatureScript returns false).
 * The option teleports the ghost: to the corpse in the open world (still a ghost; the stock reclaim delay applies), or, when the corpse is in a dungeon or raid, to that map's entrance (ObjectMgr::GetMapEntranceTrigger), where the core revives a ghost entering the map that holds its corpse (WorldSession::HandleMoveWorldportAck, 50% health and mana). The core's own entry checks (raid encounter in progress, locks) still apply and show their own message.
 */

#include "tofu_exchange_membership.h"

#include "AllCreatureScript.h"
#include "Chat.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GossipDef.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"

#include <string>

namespace TofuExchange::Assurance
{
    constexpr uint32 TEXT_HEALER = 900082;             // the spirit healer's greeting for a covered ghost
    constexpr uint32 SENDER_TELEPORT = 35;             // inside the Afterlife Assurance sender block (30 to 39); only ever on a spirit healer's menu

    struct Destination
    {
        bool dungeon = false;
        uint32 map = 0;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float o = 0.0f;
    };

    // Where the option would send this ghost; false when the option is not offered.
    bool Where(Player* player, Destination& out)
    {
        if (!player->HasPlayerFlag(PLAYER_FLAGS_GHOST) || !player->HasCorpse())
            return false;
        if (player->GetMap() && player->GetMap()->IsBattlegroundOrArena())
            return false;
        WorldLocation corpse = player->GetCorpseLocation();
        MapEntry const* entry = sMapStore.LookupEntry(corpse.GetMapId());
        if (!entry || entry->IsBattlegroundOrArena())
            return false;
        if (entry->IsDungeon())
        {
            AreaTriggerTeleport const* entrance = sObjectMgr->GetMapEntranceTrigger(corpse.GetMapId());
            if (!entrance)
                return false;
            out.dungeon = true;
            out.map = entrance->target_mapId;
            out.x = entrance->target_X;
            out.y = entrance->target_Y;
            out.z = entrance->target_Z;
            out.o = entrance->target_Orientation;
            return true;
        }
        out.dungeon = false;
        out.map = corpse.GetMapId();
        out.x = corpse.GetPositionX();
        out.y = corpse.GetPositionY();
        out.z = corpse.GetPositionZ();
        out.o = corpse.GetOrientation();
        return true;
    }
}

using namespace TofuExchange;

class TofuExchangeAssuranceSpiritHealer : public AllCreatureScript
{
public:
    TofuExchangeAssuranceSpiritHealer() : AllCreatureScript("TofuExchangeAssuranceSpiritHealer") { }

    bool CanCreatureGossipHello(Player* player, Creature* creature) override
    {
        if (!player || !creature || !creature->IsSpiritHealer() || !Club::AssuranceActive(player))
            return false;
        Assurance::Destination dest;
        if (!Assurance::Where(player, dest))
            return false;

        ClearGossipMenuFor(player);
        player->PrepareGossipMenu(creature, creature->GetGossipMenuId(), true);
        AddGossipItemFor(player, GOSSIP_ICON_CHAT, dest.dungeon ? "I'm covered by Steamwheedle Afterlife Assurance. Take me to the dungeon entrance." : "I'm covered by Steamwheedle Afterlife Assurance. Take me to my body.", Assurance::SENDER_TELEPORT, dest.dungeon ? 1 : 0);
        SendGossipMenuFor(player, Assurance::TEXT_HEALER, creature->GetGUID());
        return true;
    }

    bool CanCreatureGossipSelect(Player* player, Creature* creature, uint32 sender, uint32 /*action*/) override
    {
        if (!player || !creature || sender != Assurance::SENDER_TELEPORT || !creature->IsSpiritHealer())
            return false;
        CloseGossipMenuFor(player);

        Assurance::Destination dest;
        if (!Club::AssuranceActive(player) || !Assurance::Where(player, dest))
            return true;

        uint32 from = player->GetMapId();
        if (!player->TeleportTo(dest.map, dest.x, dest.y, dest.z, dest.o))
        {
            LOG_INFO("module", "mod-tofu-exchange: {} ({}): afterlife assurance teleport from map {} to map {} ({}) refused by the core.", player->GetName(), player->GetGUID().GetCounter(), from, dest.map, dest.dungeon ? "dungeon" : "corpse");
            return true;
        }
        ChatHandler(player->GetSession()).SendSysMessage("Your Steamwheedle Afterlife Assurance carries your spirit onward. Coinwhistle Financial Services thanks you for your business.");
        LOG_INFO("module", "mod-tofu-exchange: {} ({}): afterlife assurance used, map {} to map {} ({}).", player->GetName(), player->GetGUID().GetCounter(), from, dest.map, dest.dungeon ? "dungeon" : "corpse");
        return true;
    }
};

void AddSC_tofu_exchange_assurance()
{
    new TofuExchangeAssuranceSpiritHealer();
}
