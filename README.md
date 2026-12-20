# wow-tofuworld-exchange

Tofu Worldview module, deployed as `mod-tofu-exchange` (loader `Addmod_tofu_exchangeScripts`). Built for the mod-playerbots fork of AzerothCore (branch Playerbot); it has no mod-playerbots dependency.

Gizzlo Coinwhistle <Financial Services> (creature 900080, model of Viznik Goldgrubber) sells bonds (the Azeroth Bond Exchange), the Repair Rebate Club, Coinwhistle Spirit Express, Blackwater Lending, the Coinwhistle Note Exchange (bearer notes), the Everlook Trade Academy (profession tomes), and Everlook Trade Specializations (specialization tomes) from his first page, the Financial Services hub. A bond is an item with a real-time timer; when the timer ends it turns into a matured, defaulted, or worthless certificate, which any vendor buys.

## How it works

- Gossip: three terms, then six amounts. Kirin Tor Treasury Note (31 days, low risk), Steamwheedle Cartel Bond (15 days, medium risk), Venture Co. Opportunity Bond (3 days, high risk); 500, 1,000, 5,000, 10,000, 25,000, or 50,000 gold each. With the default odds every bond has the same expected return per day (about 0.155%). The confirm box shows the price.
- Scarcity: at most `TofuExchange.Bond.MaxPerTerm` (3) unmatured bonds of each term exist in the world (or per character with `TofuExchange.Bond.LimitScope = 1`); 0 means no limit, with no count on the bond page and no recount. The world thread recounts every 5 seconds: online players' bags and banks, offline holders' `item_instance` rows whose real-time duration has not run out, and guild banks. GM-spawned bonds count.
- Bonds: not unique, stack 1, tradable by trade window (the core refuses mail and AH for timed items). The timer runs while offline (`flagsCustom` 1). Any vendor buys an unmatured bond for 75% of its face value.
- Maturity: `ItemScript::OnExpire` rolls the conf odds and the player receives the result on the next update (bags, or mail from Gizzlo when the bags are full or the bond expired just before logout). Matured certificates pay face x 1.10, 1.2315, or 3.0186 at any vendor (green, blue, epic); defaulted ones 50% (grey); worthless ones 1 copper (grey). Results are bind on pickup.
- A bond in a guild bank does not tick (the core ticks only items in a player's bags and bank).

## Coinwhistle Repair Rebate Club

A weekly per-character membership sold by Gizzlo (`src/tofu_exchange_membership.cpp`, off unless `TofuExchange.Rebate.Enable = 1`).

- Joining takes the week's premium (by level bracket at payment: 1g, 5g, 15g, 30g, 75g for levels 1 to 29, 30 to 59, 60 to 69, 70 to 79, 80). Every 7 days the premium is taken again from the old deadline; deadlines missed while offline are paid at login, one per week, stopping at the first one the character cannot afford. Cancel stops renewal without a refund.
- Every repair (own gold or guild bank) is mailed back right away, in full: `TofuExchange.Rebate.Cap.<bracket>` is 0 (no cap) by default; a value above 0 caps the gold rebated in one paid week. The repair hook fires before the core repairs and carries no cost, so the module computes each item's cost with the core's formula and rebates the items that end at full durability (the core restores an item only when its charge succeeded).
- Each payment rolls a Member Exclusive mail: N% Landro's Pet Box and N/2% Landro's Gift Box, N = weeks paid before it.
- State: `acore_characters.tofu_exchange_membership` (product 1), loaded at startup. Gizzlo's first page shows the club option; its page is npc_text 900077 with live status lines built by the script.

## Coinwhistle Spirit Express

A weekly per-character membership sold by Gizzlo (product 2 of `src/tofu_exchange_membership.cpp`, called Afterlife Assurance in code, conf, and tables; spirit healer side in `src/tofu_exchange_assurance.cpp`; off unless `TofuExchange.Assurance.Enable = 1`). Payment, renewal, cancel, mails, and Member Exclusive gifts work like the club (premiums 10g, 30g, 80g, 150g, 250g by bracket). While the week runs, a released ghost with a corpse gets an extra option at any spirit healer ("I ride with Coinwhistle Spirit Express. Take me to my body.") that teleports it to its corpse, or after a dungeon or raid death to that dungeon's entrance, where the core revives it. Pages: npc_text 900081 (Gizzlo) and 900082 (spirit healer greeting).

## Blackwater Lending

A per-character loan sold by Gizzlo on behalf of the Blackwater Raiders (named Steamwheedle Loans until 2026-12-14; `src/tofu_exchange_loan.cpp`, off unless `TofuExchange.Loan.Enable = 1`).

- One loan at a time, of 1, 10, 50, 100, 500, or 1,000 gold ("Borrow 1,000g now; owe 1,200g later."); the character owes it plus `TofuExchange.Loan.FeePercent` (20). No deadline and no interest: the loan lasts until it is paid.
- Collection: `OnPlayerMoneyChanged` runs at the top of `Player::ModifyMoney`, so every positive amount goes to the loan first and only the rest reaches the character, with a system message showing what is left. Gizzlo also takes gold on hand ("Here's the rest of the loan").
- While a loan is open: no sending or returning mail, no cash-on-delivery mail to the borrower (refused at the sender), no trade on either side, no auction window or bids, no gold into a guild bank. Gizzlo refuses to lend while a COD mail waits in the mailbox (the core has no hook on paying one).
- Paid off: the restrictions lift at once and Gizzlo mails "Blackwater Lending: Paid in Full". State: `acore_characters.tofu_exchange_loan`, loaded at startup; rows are deleted with the character. Page: npc_text 900079 with live lines built by the script.
## Coinwhistle Note Exchange

Steamwheedle Bearer Notes (`src/tofu_exchange_notes.cpp`, off unless `TofuExchange.Notes.Enable = 1`): items 900149 to 900153, one name for all five, worth 1,000, 5,000, 10,000, 25,000, and 100,000 gold (common to legendary), stack 200, not bound. BuyPrice and SellPrice are both the face value, so any vendor cashes a note for exactly what it cost: a character can carry gold past the core's gold cap as notes.

- `Buy notes.` opens the vendor window of `npc_vendor` list 900087 (list only, no creature_template row).
- `Break down my notes` turns every note in the bags into notes one size down (100,000 = 4 x 25,000; 25,000 = 2 x 10,000 + 5,000; 10,000 = 2 x 5,000; 5,000 = 5 x 1,000).
- `Change up my notes` pays the face value of every note in the bags back in the fewest notes, largest first.
- Both run at once, on the backpack and ordinary bags only (not the bank), and only when the result fits in the freed and empty slots; otherwise nothing changes and Gizzlo says how many more slots are needed. Page: npc_text 900086. Module SQL `tofu_exchange_2026_12_20_00_bearer_notes.sql` (items, page, vendor list); the client Item.dbc rows are in wow-tofuworld-internal (`sql/db_world/tofu_2026_12_20_00_bearer_note_client_items.sql`).

## Education

The hub option `Everlook Trade Academy` (off unless `TofuExchange.Education.Enable = 1`) that opens Gizzlo's vendor window: the 14 Tome of the Grand Master items (900068 to 900081) of mod-tofu-profession-tomes, each at its item BuyPrice, no stock limit. The list is `npc_vendor` of creature 900080; Gizzlo has npcflag 129 (gossip + vendor) because the core sells only from a creature with the vendor flag.

The hub option `Everlook Trade Specializations` (same switch) opens a second vendor window: the 16 Tome of Specialization items (900092 to 900107) of mod-tofu-profession-tomes, each at its item BuyPrice, no stock limit. The list is `npc_vendor` entry 900086, a list-only entry with no creature_template row, opened with `SendListInventory(guid, 900086)`; module SQL `tofu_exchange_2026_12_16_00_specialization_vendor.sql`.

## Guild Wealth Info

A `Guild Wealth` button on the guild bank frame (client addon `addon/TofuWealth`, shipped in the Tofu addon pack) opens a window with the wealth of every member of the player's guild, online or offline: financial assets (bonds at face or expected value, bond certificates, bearer notes), auction postings after the auction house cut, gray items at vendor price, gold on characters and in the guild bank, and gold in mail, with lists by character. Characters on accounts with GM access are not counted, and account names containing "denq" are shown as their first letter and trailing digits. Off unless `TofuExchange.WealthInfo.Enable = 1`; while off the server does not answer and the addon hides its button.

The addon asks with `.tofuwealth hello` and `.tofuwealth get` on the core's addon command channel; the server answers with hidden addon whispers (prefix `TofuWealth`, the row format is in `src/tofu_exchange_wealth.cpp`). Offline members, the guild bank's items, account names, GM levels, and Jamba keep amounts (`tofu_autoalt_gold_keep` of mod-autonomous-altbots, when it exists) come from async database queries; online members, auctions, and the guild bank's gold from memory on the world thread after the map threads. A guild's snapshot is reused for 10 seconds, and a player may ask once every 5 seconds.

## Files

- `src/tofu_exchange.cpp`, `src/tofu_exchange_membership.cpp` and `.h` (Repair Rebate Club and Coinwhistle Spirit Express), `src/tofu_exchange_assurance.cpp` (Spirit Express at spirit healers), `src/tofu_exchange_loan.cpp` and `.h` (Blackwater Lending), `src/tofu_exchange_notes.cpp` and `.h` (Coinwhistle Note Exchange), `src/tofu_exchange_wealth.cpp` (Guild Wealth Info), `src/tofu_exchange.h` (bond item IDs and odds shared by the files), `src/tofu_exchange_loader.cpp`
- `addon/TofuWealth`: the Guild Wealth Info client addon
- `conf/tofu_exchange.conf.dist`
- `tools/generate_bonds.py`: the one source of the bond items, texts, and prices. It writes the module SQL below and the client item file of wow-tofuworld-internal (`sql/db_world/tofu_2026_12_08_02_bond_client_items.sql` and its revert). Never edit the generated files.
- `data/sql/db-world/updates/tofu_exchange_2026_12_08_00_bond_broker.sql`: creature_template and creature_template_model 900080, npc_text 900071 to 900076, item_template 900011 to 900067. Re-runnable. No spawn: place with `.npc add 900080`.
- `sql-revert/db-world/revert_tofu_exchange_2026_12_08_00_bond_broker.sql`: hand revert, run only after removing the module.
- `data/sql/db-world/updates/tofu_exchange_2026_12_14_01_repair_rebate_club.sql` (npc_text 900077) and `data/sql/db-characters/updates/tofu_exchange_2026_12_14_00_membership_table.sql` (the membership table), with hand reverts in `sql-revert/db-world/` and `sql-revert/db-characters/`.
- `data/sql/db-characters/updates/tofu_exchange_2026_12_14_03_loan_table.sql` (the loan table) and `data/sql/db-world/updates/tofu_exchange_2026_12_14_04_loan_page.sql` (npc_text 900079), with hand reverts in the same folders.
- `data/sql/db-world/updates/tofu_exchange_2026_12_14_06_afterlife_assurance.sql` (npc_text 900081 and 900082, Coinwhistle Spirit Express), with its hand revert in `sql-revert/db-world/`.
- `data/sql/db-world/updates/tofu_exchange_2026_12_14_05_education_vendor.sql` (npc_vendor 900080: the 14 profession tomes), with its hand revert in `sql-revert/db-world/`.
- `data/sql/db-world/updates/tofu_exchange_2026_12_20_00_bearer_notes.sql` (item_template 900149 to 900153, npc_text 900086, npc_vendor 900087), with its hand revert in `sql-revert/db-world/`.

Item IDs (term 0, 1, 2 = Kirin Tor, Steamwheedle, Venture Co.; amount 0 to 5 = 500 to 50,000 gold): 1,000 to 25,000 gold (amount 1 to 4, a = amount - 1) unmatured 900011 + term x 4 + a, matured 900023 + term x 4 + a, defaulted 900035 + term x 4 + a; 500 and 50,000 gold (e = 0 or 1) unmatured 900050 + term x 2 + e, matured 900056 + term x 2 + e, defaulted 900062 + term x 2 + e; worthless 900047 + term. Registered in `registry/ids.tsv` of wow-tofuworld-internal: creature 900080, 900086, and 900087 (the last two npc_vendor lists only), npc_text 900071 to 900079, 900081, 900082, and 900086, item 900011 to 900067 and 900149 to 900153.

## Install

1. Clone into `C:\azerothcore\modules\mod-tofu-exchange` (on Tofu, via the `WoW Projects\modules` deploy set), re-run CMake, and build RelWithDebInfo.
2. Copy `tofu_exchange.conf.dist` to `configs\modules\tofu_exchange.conf` and set `TofuExchange.Enable = 1`.
3. Publish the client patch with the bond item records, start the worldserver (the updater applies the module SQL), then `.npc add 900080`.

Startup log lines: `mod-tofu-exchange: bond broker enabled (max 3 per term; full/default/worthless Kirin Tor 93/5/2, Steamwheedle 77/15/8, Venture Co. 25/50/25).` `mod-tofu-exchange: education vendor enabled.`, `mod-tofu-exchange: coinwhistle note exchange enabled.`, `mod-tofu-exchange: guild wealth info enabled.`, and `mod-tofu-exchange: guild wealth info reads Jamba keep amounts: yes (tofu_autoalt_gold_keep).` (with `MaxPerTerm = 0` the first reads `bond broker enabled (no limit; ...)`)
