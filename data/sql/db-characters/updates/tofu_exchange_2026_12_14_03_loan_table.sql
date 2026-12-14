-- wow-tofuworld-exchange: loan table for Gizzlo's Steamwheedle Perpetual Advance. Hand-written (not generated).
-- Changes: creates acore_characters.tofu_exchange_loan if missing. One row per character with an open loan; the row is deleted when the loan is paid off or the character is deleted. No stock tables change.
-- Schema: acore_characters. Applied by the worldserver updater as a module file (state MODULE). Re-runnable: CREATE TABLE IF NOT EXISTS, no data.
-- Needs: a worldserver restart (the module loads the table at startup).
-- Check: SELECT COUNT(*) FROM information_schema.columns WHERE table_schema = 'acore_characters' AND table_name = 'tofu_exchange_loan'; -- expected 5
-- Revert: sql-revert/db-characters/revert_tofu_exchange_2026_12_14_03_loan_table.sql (run by hand, after removing the module; forgives every open loan)

CREATE TABLE IF NOT EXISTS `tofu_exchange_loan` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `principal_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'copper borrowed',
  `owed_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'copper owed at borrowing (principal plus fee)',
  `left_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'copper still to pay',
  `taken_at` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'unix time the loan was taken',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-exchange Steamwheedle Perpetual Advance loans';
