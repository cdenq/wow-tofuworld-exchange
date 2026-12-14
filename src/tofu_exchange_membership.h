/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): weekly memberships sold by Gizzlo Coinwhistle.
 *
 * Product 1: Coinwhistle Repair Rebate Club (senders 20 to 29). Product 2: Coinwhistle Spirit Express, called Afterlife Assurance in code (senders 30 to 39; its spirit healer option is in tofu_exchange_assurance.cpp). The broker's gossip script (tofu_exchange.cpp) calls AddHubOption on its first page and passes every select whose sender is in [SENDER_FIRST, SENDER_LAST] to OnSelect.
 */

#ifndef TOFU_EXCHANGE_MEMBERSHIP_H
#define TOFU_EXCHANGE_MEMBERSHIP_H

#include "Define.h"

class Creature;
class Player;

namespace TofuExchange::Club
{
    constexpr uint32 SENDER_FIRST = 20;
    constexpr uint32 SENDER_LAST = 39;

    // Adds "Repair Rebate Club" (TofuExchange.Rebate.Enable) and "Coinwhistle Spirit Express" (TofuExchange.Assurance.Enable) to the current gossip menu.
    void AddHubOption(Player* player);

    // Handles a membership select. Returns false when the caller should show its own first page (a product's Back option, a product that is off, or a sender outside the membership range).
    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 action);

    // True while the player's Afterlife Assurance period runs (paid, not yet past its deadline) and the product is on.
    bool AssuranceActive(Player* player);
}

void AddSC_tofu_exchange_membership();

#endif
