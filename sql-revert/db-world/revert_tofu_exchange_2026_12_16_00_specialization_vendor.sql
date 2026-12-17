-- Revert of tofu_exchange_2026_12_16_00_specialization_vendor.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Removes npc_vendor list 900086 (Gizzlo's Everlook Trade Specializations tomes).
-- Check: SELECT COUNT(*) FROM acore_world.npc_vendor WHERE entry = 900086; -- expected 0

DELETE FROM `npc_vendor` WHERE `entry` = 900086;
