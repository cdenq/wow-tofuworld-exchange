-- Revert of tofu_exchange_2026_12_20_00_bearer_notes.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Removes the five Steamwheedle Bearer Notes (item_template 900149 to 900153), the Coinwhistle Note Exchange page (npc_text 900086), and npc_vendor list 900087. Notes still held by players become unknown items; cash them at a vendor first.
-- Check: SELECT (SELECT COUNT(*) FROM acore_world.item_template WHERE entry BETWEEN 900149 AND 900153) + (SELECT COUNT(*) FROM acore_world.npc_text WHERE ID = 900086) + (SELECT COUNT(*) FROM acore_world.npc_vendor WHERE entry = 900087); -- expected 0

DELETE FROM `item_template` WHERE `entry` BETWEEN 900149 AND 900153;
DELETE FROM `npc_text` WHERE `ID` = 900086;
DELETE FROM `npc_vendor` WHERE `entry` = 900087;
