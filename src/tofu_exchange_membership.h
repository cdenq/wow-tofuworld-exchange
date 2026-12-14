/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): weekly memberships sold by Gizzlo Coinwhistle.
 *
 * Product 1: Coinwhistle Repair Rebate Club. The broker's gossip script (tofu_exchange.cpp) calls AddHubOption on its first page and passes every select whose sender is in [SENDER_FIRST, SENDER_LAST] to OnSelect.
 */

#ifndef TOFU_EXCHANGE_MEMBERSHIP_H
#define TOFU_EXCHANGE_MEMBERSHIP_H

#include "Define.h"

class Creature;
class Player;

namespace TofuExchange::Club
{
    constexpr uint32 SENDER_FIRST = 20;
    constexpr uint32 SENDER_LAST = 29;

    // Adds "Repair Rebate Club" to the current gossip menu when TofuExchange.Rebate.Enable is on.
    void AddHubOption(Player* player);

    // Handles a club select. Returns false when the caller should show its own first page (the club's Back option, or a sender outside the club range).
    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 action);
}

void AddSC_tofu_exchange_membership();

#endif
