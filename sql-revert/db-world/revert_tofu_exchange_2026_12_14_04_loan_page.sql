-- Revert of tofu_exchange_2026_12_14_04_loan_page.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Removes npc_text 900079 (Gizzlo's Steamwheedle Perpetual Advance page).
-- Check: SELECT COUNT(*) FROM acore_world.npc_text WHERE ID = 900079; -- expected 0

DELETE FROM `npc_text` WHERE `ID` = 900079;
