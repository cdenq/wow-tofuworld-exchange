/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): Coinwhistle Note Exchange, the Steamwheedle Bearer Notes sold by Gizzlo Coinwhistle.
 *
 * The broker's gossip script (tofu_exchange.cpp) calls AddHubOption on its first page and passes every select whose sender is in [SENDER_FIRST, SENDER_LAST] to OnSelect.
 */

#ifndef TOFU_EXCHANGE_NOTES_H
#define TOFU_EXCHANGE_NOTES_H

#include "Define.h"

class Creature;
class Player;

namespace TofuExchange::Notes
{
    constexpr uint32 SENDER_FIRST = 60;
    constexpr uint32 SENDER_LAST = 69;

    // Adds "Coinwhistle Note Exchange" to the current gossip menu when TofuExchange.Enable and TofuExchange.Notes.Enable are on.
    void AddHubOption(Player* player);

    // Handles a note exchange select. Returns false when the caller should show its own first page (the page's Back option, the service being off, or a sender outside the range).
    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 action);

    // True for a Steamwheedle Bearer Note (items 900149 to 900153).
    bool IsNote(uint32 entry);
}

void AddSC_tofu_exchange_notes();

#endif
