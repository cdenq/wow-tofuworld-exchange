-- Revert of tofu_exchange_2026_12_14_06_afterlife_assurance.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Removes npc_text 900081 (Coinwhistle Spirit Express page) and 900082 (spirit healer greeting for covered ghosts). Afterlife Assurance rows in acore_characters.tofu_exchange_membership (product 2) are left; they are removed with the membership table's own revert.
-- Check: SELECT COUNT(*) FROM acore_world.npc_text WHERE ID IN (900081, 900082); -- expected 0

DELETE FROM `npc_text` WHERE `ID` IN (900081, 900082);
