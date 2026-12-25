/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): weekly memberships sold by Gizzlo Coinwhistle.
 *
 * Product 1: Coinwhistle Repair Rebate Club (senders 20 to 29). Product 2: Coinwhistle Spirit Express, called Afterlife Assurance in code (senders 30 to 39; its spirit healer option is in tofu_exchange_assurance.cpp). The broker's gossip script (tofu_exchange.cpp) calls AddHubOption on its first page and passes every select whose sender is in [SENDER_FIRST, SENDER_LAST] to OnSelect.
 */

#ifndef TOFU_EXCHANGE_MEMBERSHIP_H
#define TOFU_EXCHANGE_MEMBERSHIP_H

#include "Define.h"

#include <vector>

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

    // Lifetime weeks a character has paid for a product (1 Repair Rebate Club, 2 Spirit Express), lapsed memberships included; for mod-forever-journal's achievements. Safe from any thread.
    uint32 WeeksPaid(uint32 guid, uint32 product);

    // One membership a character holds now, for Guild Wealth Info.
    struct Subscription
    {
        uint32 product = 0;                            // 1 Repair Rebate Club, 2 Spirit Express
        uint32 due = 0;                                // copper of the next payment at the given level; 0 when canceled
        uint32 secondsLeft = 0;                        // until the paid week ends; 0 = ended while offline, renews at the next login
        bool renews = false;                           // false = canceled, runs out
    };

    // The memberships of a character, online or offline, whose product is on. Lapsed and never-joined products are left out. Safe from any thread.
    std::vector<Subscription> Subscriptions(uint32 guid, uint8 level);
}

void AddSC_tofu_exchange_membership();

#endif
