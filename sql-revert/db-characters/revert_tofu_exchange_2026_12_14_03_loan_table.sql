-- Revert of tofu_exchange_2026_12_14_03_loan_table.sql (wow-tofuworld-exchange). Run by hand in HeidiSQL against acore_characters only after the module is removed from the build, or the updater re-applies the forward file at the next start.
-- Drops tofu_exchange_loan: every open Steamwheedle Perpetual Advance is forgiven. Back up first (Backup.bat).
-- Check: SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = 'acore_characters' AND table_name = 'tofu_exchange_loan'; -- expected 0

DROP TABLE IF EXISTS `tofu_exchange_loan`;
