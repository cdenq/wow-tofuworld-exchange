/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): Steamwheedle Perpetual Advance, a per-character loan sold by Gizzlo Coinwhistle.
 *
 * The broker's gossip script (tofu_exchange.cpp) calls AddHubOption on its first page and passes every select whose sender is in [SENDER_FIRST, SENDER_LAST] to OnSelect.
 */

#ifndef TOFU_EXCHANGE_LOAN_H
#define TOFU_EXCHANGE_LOAN_H

#include "Define.h"

class Creature;
class Player;

namespace TofuExchange::Loan
{
    constexpr uint32 SENDER_FIRST = 40;
    constexpr uint32 SENDER_LAST = 49;

    // Adds "Steamwheedle Perpetual Advance" to the current gossip menu when TofuExchange.Loan.Enable is on.
    void AddHubOption(Player* player);

    // Handles a loan select. Returns false when the caller should show its own first page (the loan page's Back option, or a sender outside the loan range).
    bool OnSelect(Player* player, Creature* creature, uint32 sender, uint32 action);
}

void AddSC_tofu_exchange_loan();

#endif
