-- wow-tofuworld-exchange: membership table for Gizzlo's weekly memberships (product 1 = Coinwhistle Repair Rebate Club). Hand-written (not generated).
-- Changes: creates acore_characters.tofu_exchange_membership if missing. One row per character and product; rows stay after a membership ends (lifetime weeks paid). No stock tables change.
-- Schema: acore_characters. Applied by the worldserver updater as a module file (state MODULE). Re-runnable: CREATE TABLE IF NOT EXISTS, no data.
-- Needs: a worldserver restart (the module loads the table at startup).
-- Check: SELECT COUNT(*) FROM information_schema.columns WHERE table_schema = 'acore_characters' AND table_name = 'tofu_exchange_membership'; -- expected 8
-- Revert: sql-revert/db-characters/revert_tofu_exchange_2026_12_14_00_membership_table.sql (run by hand, after removing the module; drops every membership)

CREATE TABLE IF NOT EXISTS `tofu_exchange_membership` (
  `guid` INT UNSIGNED NOT NULL COMMENT 'characters.guid',
  `product` TINYINT UNSIGNED NOT NULL COMMENT '1 = Repair Rebate Club',
  `autorenew` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '1 = the premium is taken again at the deadline',
  `period_end` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'unix time the paid week ends; 0 = not a member now',
  `weeks_paid` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'lifetime weeks paid',
  `premium_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'premium paid for the current week',
  `cap_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'rebate cap of the current week',
  `rebated_copper` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'rebated so far in the current week',
  PRIMARY KEY (`guid`, `product`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='mod-tofu-exchange weekly memberships';
