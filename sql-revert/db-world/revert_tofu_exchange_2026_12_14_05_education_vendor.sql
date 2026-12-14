-- Revert of tofu_exchange_2026_12_14_05_education_vendor.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Removes the npc_vendor list of creature 900080 (Gizzlo's Education tomes).
-- Check: SELECT COUNT(*) FROM acore_world.npc_vendor WHERE entry = 900080; -- expected 0

DELETE FROM `npc_vendor` WHERE `entry` = 900080;
