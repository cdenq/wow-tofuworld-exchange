/*
 * wow-tofuworld-exchange (deployed as mod-tofu-exchange): bond item IDs and odds shared by the bond broker (tofu_exchange.cpp) and the other parts of the module.
 *
 * The item ID layout must match tools/generate_bonds.py. Definitions are in tofu_exchange.cpp.
 */

#ifndef TOFU_EXCHANGE_H
#define TOFU_EXCHANGE_H

#include "Define.h"

namespace TofuExchange
{
    constexpr uint32 TERMS = 3;                        // 0 Kirin Tor, 1 Steamwheedle, 2 Venture Co.
    constexpr uint32 AMOUNTS = 6;                      // 500, 1,000, 5,000, 10,000, 25,000, 50,000 gold
    constexpr uint32 BOND_ITEM_FIRST = 900011;         // every bond item (unmatured and results) is in 900011 to 900067
    constexpr uint32 BOND_ITEM_LAST = 900067;
    constexpr uint32 WORTHLESS_FIRST = 900047;         // + term, 900047 to 900049

    uint32 UnmaturedEntry(uint32 term, uint32 amount);
    uint32 MaturedEntry(uint32 term, uint32 amount);
    uint32 DefaultedEntry(uint32 term, uint32 amount);

    // True for an unmatured bond, with its term and amount index.
    bool DecodeUnmatured(uint32 entry, uint32& term, uint32& amount);

    // The current conf odds of a term in percent; worthless is the rest. Safe from any thread.
    void BondOdds(uint32 term, uint32& fullChance, uint32& defaultChance);
}

#endif
