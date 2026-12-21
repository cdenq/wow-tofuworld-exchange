#!/usr/bin/env python3
"""Generate the Financial Services (bond broker) SQL of wow-tofuworld-exchange (mod-tofu-exchange).

One source for every bond item: this file. It writes four files:
  <module>/data/sql/db-world/updates/tofu_exchange_2026_12_08_00_bond_broker.sql   (creature, model, npc_text, 57 items)
  <module>/sql-revert/db-world/revert_tofu_exchange_2026_12_08_00_bond_broker.sql
  <internal>/sql/db_world/<client file>.sql   (item_dbc rows and "-- client-item:" lines for the client build, step 1e)
  <internal>/sql/revert/db_world/revert_<client file>.sql

Usage: python3 -I tools/generate_bonds.py --module . --internal ../wow-tofuworld-internal --client-file tofu_2026_12_08_02_bond_client_items
Never edit the generated files; change this script and run it again.

Item ID layout (must match src/tofu_exchange.cpp, ItemEntry):
  term 0, 1, 2 = Kirin Tor (31 days), Steamwheedle (15 days), Venture Co. (3 days).
  amount 0 to 5 = 500, 1,000, 5,000, 10,000, 25,000, 50,000 gold.
  Amounts 1 to 4 keep the first block (a = amount - 1), so bonds issued before the six sizes stay valid:
    unmatured  900011 + term * 4 + a   (900011 to 900022)
    matured    900023 + term * 4 + a   (900023 to 900034)
    defaulted  900035 + term * 4 + a   (900035 to 900046)
  Amounts 0 and 5 use the second block (e = 0 for 500, 1 for 50,000):
    unmatured  900050 + term * 2 + e   (900050 to 900055)
    matured    900056 + term * 2 + e   (900056 to 900061)
    defaulted  900062 + term * 2 + e   (900062 to 900067)
  worthless  900047 + term (900047 to 900049), one per term.
"""
import argparse
import os

NPC_ENTRY = 900080
NPC_DISPLAY = 7160  # model of Viznik Goldgrubber <Banker> 2625, Booty Bay (not changed)
TEXT_GREETING = 900071
TEXT_TERM_FIRST = 900072
TEXT_CLOSED = 900075
TEXT_HUB = 900076
SUBNAME = 'Financial Services'
MODULE_FILE = 'tofu_exchange_2026_12_08_00_bond_broker'

UNMATURED_FIRST = 900011
MATURED_FIRST = 900023
DEFAULTED_FIRST = 900035
WORTHLESS_FIRST = 900047
EXTRA_UNMATURED_FIRST = 900050
EXTRA_MATURED_FIRST = 900056
EXTRA_DEFAULTED_FIRST = 900062
ITEM_LAST = 900067

AMOUNTS = [500, 1000, 5000, 10000, 25000, 50000]
GOLD_CAP_COPPER = 2147483646  # MAX_MONEY_AMOUNT in the core's Player.h
DEFAULT_RECOVERY = 0.5
EARLY_CASHOUT = 0.75
WORTHLESS_SELL_COPPER = 1

# class 15 Miscellaneous, subclass 0 Junk; InventoryType 0; sound and material -1 (same values in item_dbc, so the core's Item.dbc check logs nothing)
ITEM_CLASS = 15
ITEM_SUBCLASS = 0
ITEM_SOUND = -1
ITEM_MATERIAL = -1
# Unmatured and matured bonds show an icon by size (index = amount): 500 INV_Scroll_03, 1,000 and 5,000 INV_Scroll_06, 10,000 and 25,000 INV_Scroll_05, 50,000 INV_Scroll_04 (stock ItemDisplayInfo IDs)
AMOUNT_DISPLAYS = [811, 15274, 15274, 1097, 1097, 634]
DISPLAY_DEFAULTED = 7629  # INV_Misc_Note_06
DISPLAY_WORTHLESS = 8628  # INV_Misc_Note_04

TERMS = [
    {
        'days': 31, 'issuer': 'Kirin Tor Treasury Note', 'multiplier': 1.10, 'matured_quality': 2, 'chance': 'high',
        'unmatured': 'Issued by the Treasury of Dalaran. Bought at {face} gold with a {chance} chance of maturing into {payout} gold after {days} days. Can be sold before then for a premature sellout.',
        'matured': 'Stamped PAID IN FULL by the Treasury of Dalaran. Any vendor will redeem it for {payout} gold.',
        'defaulted': 'Payments suspended pending an inquiry into the Nexus. Any vendor will pay {recovery} gold for what is left.',
        'worthless': 'The Treasury of Dalaran has no record of this note.',
    },
    {
        'days': 15, 'issuer': 'Steamwheedle Cartel Bond', 'multiplier': 1.2315, 'matured_quality': 3, 'chance': 'medium',
        'unmatured': 'Backed by the trade fleet of the Steamwheedle Cartel. Bought at {face} gold with a {chance} chance of maturing into {payout} gold after {days} days. Can be sold before then for a premature sellout.',
        'matured': 'Countersigned by a cartel clerk in Booty Bay. Any vendor will redeem it for {payout} gold.',
        'defaulted': 'The Cartel cites unforeseen pirate activity. Any vendor will pay {recovery} gold for what is left.',
        'worthless': 'The accountants of Booty Bay laughed until they cried.',
    },
    {
        'days': 3, 'issuer': 'Venture Co. Opportunity Bond', 'multiplier': 3.0186, 'matured_quality': 4, 'chance': 'low',
        'unmatured': 'A once-in-a-lifetime Venture Co. opportunity. Bought at {face} gold with a {chance} chance of maturing into {payout} gold after {days} days. Can be sold before then for a premature sellout.',
        'matured': 'Against all odds, the Venture Co. paid. Any vendor will redeem it for {payout} gold.',
        'defaulted': 'Proceeds were reinvested in a lumber mill in Stonetalon, which burned down. Any vendor will pay {recovery} gold for what is left.',
        'worthless': 'The Venture Co. regrets nothing.',
    },
]

HUB = ("Gizzlo Coinwhistle, Financial Services. Every market in Azeroth is a game, $n, and the house doesn't always have to win. "
       "Some lend their gold and wait. Some bet on who pays and who folds. The bold buy low, sell high, and hope the Cartel isn't watching.$B$B"
       "I've put my services at the disposal of the Tofu guilds, Worldview and Challengers alike. What'll it be?")
GREETING = ("Welcome to the Azeroth Bond Exchange. So you want to put your gold to work, $n. A bond is simple: you lend an issuer your gold, and they pay it back with interest when the term ends. "
            "Lend to the Kirin Tor, the Steamwheedle Cartel, or, if you have nerves of thorium, the Venture Company. "
            "Only three bonds of each term are in circulation at a time.$B$B"
            "Need your gold back early? Any vendor will buy a bond for three quarters of what you paid. "
            "Hold it to maturity and collect, if the issuer pays.")
TERM_TEXTS = [
    "The Treasury of Dalaran. Thirty-one days, ten percent, and the safest paper in Northrend. Mostly.$B$BFor low risk, at what level of bond do you wish to buy?",
    "The Steamwheedle Cartel. Fifteen days, twenty-three percent. Their ships usually come in.$B$BFor medium risk, at what level of bond do you wish to buy?",
    "The Venture Company. Three days, and you could triple your gold. Or lose all of it. Don't ask what they do with the gold.$B$BFor high risk, at what level of bond do you wish to buy?",
]
CLOSED = "The exchange is closed for an audit, $n. Come back later."


def sql_str(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "''") + "'"


def gold(n):
    return '{:,}'.format(int(round(n)))


def item_entry(first_block, extra_block, term, amount):
    if amount in (0, len(AMOUNTS) - 1):
        return extra_block + term * 2 + (0 if amount == 0 else 1)
    return first_block + term * 4 + amount - 1


def items():
    rows = []  # (entry, name, display, quality, buy, sell, bonding, duration, flagsCustom, script, description)
    for t, term in enumerate(TERMS):
        for a, face in enumerate(AMOUNTS):
            fields = {'face': gold(face), 'early': gold(face * EARLY_CASHOUT), 'payout': gold(face * term['multiplier']), 'recovery': gold(face * DEFAULT_RECOVERY), 'chance': term['chance'], 'days': term['days']}
            label = term['issuer']
            rows.append((item_entry(UNMATURED_FIRST, EXTRA_UNMATURED_FIRST, t, a), label, AMOUNT_DISPLAYS[a], 1, face * 10000, int(round(face * EARLY_CASHOUT * 10000)), 1, term['days'] * 86400, 1, 'item_tofu_exchange_bond', term['unmatured'].format(**fields)))
            rows.append((item_entry(MATURED_FIRST, EXTRA_MATURED_FIRST, t, a), 'Matured ' + label, AMOUNT_DISPLAYS[a], term['matured_quality'], 0, int(round(face * term['multiplier'] * 10000)), 1, 0, 0, '', term['matured'].format(**fields)))
            rows.append((item_entry(DEFAULTED_FIRST, EXTRA_DEFAULTED_FIRST, t, a), 'Defaulted ' + label, DISPLAY_DEFAULTED, 0, 0, int(round(face * DEFAULT_RECOVERY * 10000)), 1, 0, 0, '', term['defaulted'].format(**fields)))
        rows.append((WORTHLESS_FIRST + t, 'Worthless ' + term['issuer'], DISPLAY_WORTHLESS, 0, 0, WORTHLESS_SELL_COPPER, 1, 0, 0, '', term['worthless']))
    rows.sort()
    assert [r[0] for r in rows] == list(range(UNMATURED_FIRST, ITEM_LAST + 1)), 'item IDs must be 900011 to 900067 with no gap'
    for r in rows:
        assert len(r[10]) <= 255, 'description over 255 characters: %d' % r[0]
        assert r[4] <= GOLD_CAP_COPPER and r[5] <= GOLD_CAP_COPPER, 'price over the gold cap: %d' % r[0]
    return rows


def module_sql():
    rows = items()
    out = []
    out.append('-- wow-tofuworld-exchange: Gizzlo Coinwhistle <%s> (bond broker) and the 57 bond items. Generated by tools/generate_bonds.py; do not edit by hand.' % SUBNAME)
    out.append('-- Changes: creature_template %d (ScriptName npc_tofu_bond_broker, npcflag 129 = gossip 1 + vendor 128 (the core sells the Coinwhistle Mint list, npc_vendor 900087, only from a creature with the vendor flag), faction 35, gossip built by the script), creature_template_model %d (display %d, the model of Viznik Goldgrubber 2625, not changed), npc_text %d (Financial Services hub greeting), %d (bond page), %d to %d (term menus), %d (closed); item_template %d to %d. No stock rows change. No spawn: place with .npc add %d.' % (NPC_ENTRY, NPC_ENTRY, NPC_DISPLAY, TEXT_HUB, TEXT_GREETING, TEXT_TERM_FIRST, TEXT_TERM_FIRST + 2, TEXT_CLOSED, UNMATURED_FIRST, ITEM_LAST, NPC_ENTRY))
    out.append('-- Items (face 500, 1,000, 5,000, 10,000, 25,000, 50,000 gold): unmatured %d to %d and %d to %d (Quality 1, duration 31, 15, or 3 days in real time: flagsCustom 1; BuyPrice = face value, read by the module; SellPrice = 75%% of face; bind on pickup; ScriptName item_tofu_exchange_bond), matured %d to %d and %d to %d (Quality 2, 3, 4 by term; bind on pickup; SellPrice = face x 1.10, 1.2315, 3.0186), defaulted %d to %d and %d to %d (Quality 0; bind on pickup; SellPrice = 50%% of face), worthless %d to %d (Quality 0; bind on pickup; SellPrice 1 copper). All class 15 subclass 0, stack 1, not unique.' % (UNMATURED_FIRST, UNMATURED_FIRST + 11, EXTRA_UNMATURED_FIRST, EXTRA_UNMATURED_FIRST + 5, MATURED_FIRST, MATURED_FIRST + 11, EXTRA_MATURED_FIRST, EXTRA_MATURED_FIRST + 5, DEFAULTED_FIRST, DEFAULTED_FIRST + 11, EXTRA_DEFAULTED_FIRST, EXTRA_DEFAULTED_FIRST + 5, WORTHLESS_FIRST, WORTHLESS_FIRST + 2))
    out.append('-- Client: the client Item.dbc rows come from the internal repo file sql/db_world/<client file> (item_dbc and "-- client-item:" lines); without them the items show no tooltip and cannot be right-clicked.')
    out.append('-- Schema: acore_world. Applied by the worldserver updater as a module file (state MODULE). Re-runnable: DELETE, then INSERT with fixed values, on this module\'s registered IDs only.')
    out.append('-- Needs: a worldserver restart; players relaunch through the Tofu launcher (clears Cache) after any change to names or texts.')
    out.append('-- Check: SELECT entry, name, subname, npcflag, faction, ScriptName FROM acore_world.creature_template WHERE entry = %d; -- expected %d, Gizzlo Coinwhistle, %s, 129, 35, npc_tofu_bond_broker' % (NPC_ENTRY, NPC_ENTRY, SUBNAME))
    out.append('--        SELECT Quality, bonding, COUNT(*) FROM acore_world.item_template WHERE entry BETWEEN %d AND %d GROUP BY 1, 2; -- expected 0 1 21, 1 1 18, 2 1 6, 3 1 6, 4 1 6' % (UNMATURED_FIRST, ITEM_LAST))
    out.append('--        SELECT COUNT(*) FROM acore_world.item_template WHERE entry BETWEEN %d AND %d AND duration > 0 AND flagsCustom = 1 AND ScriptName = \'item_tofu_exchange_bond\'; -- expected 18' % (UNMATURED_FIRST, ITEM_LAST))
    out.append('-- Revert: sql-revert/db-world/revert_%s.sql (run by hand, after removing the module)' % MODULE_FILE)
    out.append('')
    out.append('DELETE FROM `creature_template` WHERE `entry` = %d;' % NPC_ENTRY)
    out.append('INSERT INTO `creature_template` (`entry`, `difficulty_entry_1`, `difficulty_entry_2`, `difficulty_entry_3`, `KillCredit1`, `KillCredit2`, `name`, `subname`, `IconName`, `gossip_menu_id`, `minlevel`, `maxlevel`, `exp`, `faction`, `npcflag`, `speed_walk`, `speed_run`, `speed_swim`, `speed_flight`, `detection_range`, `rank`, `dmgschool`, `DamageModifier`, `BaseAttackTime`, `RangeAttackTime`, `BaseVariance`, `RangeVariance`, `unit_class`, `unit_flags`, `unit_flags2`, `dynamicflags`, `family`, `type`, `type_flags`, `lootid`, `pickpocketloot`, `skinloot`, `PetSpellDataId`, `VehicleId`, `mingold`, `maxgold`, `AIName`, `MovementType`, `HoverHeight`, `HealthModifier`, `ManaModifier`, `ArmorModifier`, `ExperienceModifier`, `RacialLeader`, `movementId`, `RegenHealth`, `CreatureImmunitiesId`, `flags_extra`, `ScriptName`, `VerifiedBuild`) VALUES')
    out.append("(%d, 0, 0, 0, 0, 0, 'Gizzlo Coinwhistle', %s, '', 0, 80, 80, 0, 35, 129, 1, 1.14286, 1, 1, 20, 0, 0, 1, 2000, 2000, 1, 1, 1, 256, 2048, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, '', 0, 1, 1, 1, 1, 1, 0, 0, 1, 0, 0, 'npc_tofu_bond_broker', 0);" % (NPC_ENTRY, sql_str(SUBNAME)))
    out.append('')
    out.append('DELETE FROM `creature_template_model` WHERE `CreatureID` = %d;' % NPC_ENTRY)
    out.append('INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`, `VerifiedBuild`) VALUES')
    out.append('(%d, 0, %d, 1, 1, 0);' % (NPC_ENTRY, NPC_DISPLAY))
    out.append('')
    texts = [(TEXT_GREETING, GREETING)] + [(TEXT_TERM_FIRST + i, s) for i, s in enumerate(TERM_TEXTS)] + [(TEXT_CLOSED, CLOSED), (TEXT_HUB, HUB)]
    out.append('DELETE FROM `npc_text` WHERE `ID` IN (%s);' % ', '.join(str(i) for i, _ in texts))
    out.append('INSERT INTO `npc_text` (`ID`, `text0_0`, `text0_1`, `BroadcastTextID0`, `lang0`, `Probability0`, `VerifiedBuild`) VALUES')
    out.append(',\n'.join('(%d, %s, %s, 0, 0, 1, 0)' % (i, sql_str(s), sql_str(s)) for i, s in texts) + ';')
    out.append('')
    out.append('DELETE FROM `item_template` WHERE `entry` BETWEEN %d AND %d;' % (UNMATURED_FIRST, ITEM_LAST))
    out.append('INSERT INTO `item_template` (`entry`, `class`, `subclass`, `SoundOverrideSubclass`, `name`, `displayid`, `Quality`, `BuyCount`, `BuyPrice`, `SellPrice`, `InventoryType`, `maxcount`, `stackable`, `bonding`, `description`, `Material`, `duration`, `ScriptName`, `flagsCustom`, `VerifiedBuild`) VALUES')
    vals = []
    for e, name, disp, q, buy, sell, bond, dur, fc, script, desc in rows:
        vals.append('(%d, %d, %d, %d, %s, %d, %d, 1, %d, %d, 0, 0, 1, %d, %s, %d, %d, %s, %d, 0)' % (e, ITEM_CLASS, ITEM_SUBCLASS, ITEM_SOUND, sql_str(name), disp, q, buy, sell, bond, sql_str(desc), ITEM_MATERIAL, dur, sql_str(script), fc))
    out.append(',\n'.join(vals) + ';')
    return '\n'.join(out) + '\n'


def module_revert():
    return '\n'.join([
        '-- Revert of %s.sql (wow-tofuworld-exchange). Generated by tools/generate_bonds.py. Run by hand in HeidiSQL against acore_world only after the module is removed from the build, or the updater re-applies the forward file at the next start.' % MODULE_FILE,
        '-- Removes creature_template and creature_template_model %d, npc_text %d to %d, and item_template %d to %d. Delete Gizzlo\'s spawns first with .npc delete; bonds still in characters\' bags become unknown items (remove them from acore_characters.item_instance by itemEntry first).' % (NPC_ENTRY, TEXT_GREETING, TEXT_HUB, UNMATURED_FIRST, ITEM_LAST),
        '-- Check: SELECT COUNT(*) FROM acore_world.item_template WHERE entry BETWEEN %d AND %d; -- expected 0' % (UNMATURED_FIRST, ITEM_LAST),
        '',
        'DELETE FROM `creature_template` WHERE `entry` = %d;' % NPC_ENTRY,
        'DELETE FROM `creature_template_model` WHERE `CreatureID` = %d;' % NPC_ENTRY,
        'DELETE FROM `npc_text` WHERE `ID` BETWEEN %d AND %d;' % (TEXT_GREETING, TEXT_HUB),
        'DELETE FROM `item_template` WHERE `entry` BETWEEN %d AND %d;' % (UNMATURED_FIRST, ITEM_LAST),
    ]) + '\n'


def client_sql(name):
    rows = items()
    out = [
        '-- File:     %s.sql' % name,
        '-- Schema:   acore_world',
        '-- Theme:    items (claude/state/sql/items.md)',
        '-- Changes:  Item.dbc records for the 57 bond items %d to %d of mod-tofu-exchange (wow-tofuworld-exchange, whose module SQL owns their item_template rows), on the server (item_dbc) and, through the client patch, in the client. Without a client Item.dbc row the 3.3.5a client shows these items with no tooltip and they cannot be right-clicked (so not sold to a vendor). Values match the module\'s item_template rows (class 15, subclass 0, sound -1, material -1, InventoryType 0, sheath 0, the displayid of each). Displays are stock icons, by bond size for unmatured and matured items: 811 INV_Scroll_03 (500g), 15274 INV_Scroll_06 (1,000g and 5,000g), 1097 INV_Scroll_05 (10,000g and 25,000g), 634 INV_Scroll_04 (50,000g); then 7629 INV_Misc_Note_06, 8628 INV_Misc_Note_04. No stock row is changed. Generated by wow-tofuworld-exchange tools/generate_bonds.py; do not edit by hand.' % (UNMATURED_FIRST, ITEM_LAST),
        '-- Client:   needs the client patch built from this file (client-patches/build_patches.sh step 1e, tools/build_item_icons.py): new Item.dbc rows %d to %d in patch-z. Publish the patch before players use the bonds.' % (UNMATURED_FIRST, ITEM_LAST),
    ]
    for e, name_, disp, *_ in rows:
        out.append('-- client-item: item %d class %d subclass %d sound %d material %d display %d inventory 0 sheath 0' % (e, ITEM_CLASS, ITEM_SUBCLASS, ITEM_SOUND, ITEM_MATERIAL, disp))
    out += [
        '-- IDs:      item %d to %d, registered to tofu-exchange in registry/ids.tsv.' % (UNMATURED_FIRST, ITEM_LAST),
        '-- Reload:   worldserver restart (item_dbc loads at startup); players relaunch through the Tofu launcher (clears Cache)',
        '-- Check:    SELECT COUNT(*), MIN(ID), MAX(ID) FROM acore_world.item_dbc WHERE ID BETWEEN %d AND %d AND ClassID = 15 AND SubclassID = 0; -- expected 57, %d, %d' % (UNMATURED_FIRST, ITEM_LAST, UNMATURED_FIRST, ITEM_LAST),
        '--           No "Item (Entry: 9000xx)" line in the worldserver startup log for these IDs; in game a bond shows its tooltip and sells to a vendor.',
        '-- Undo:     sql/revert/db_world/revert_%s.sql, then a patch release built without this file in step 1e' % name,
        '-- Re-runnable: yes (REPLACE INTO with fixed values)',
        '',
        'REPLACE INTO `item_dbc` (`ID`, `ClassID`, `SubclassID`, `Sound_Override_Subclassid`, `Material`, `DisplayInfoID`, `InventoryType`, `SheatheType`) VALUES',
        ',\n'.join('(%d, %d, %d, %d, %d, %d, 0, 0)' % (r[0], ITEM_CLASS, ITEM_SUBCLASS, ITEM_SOUND, ITEM_MATERIAL, r[2]) for r in rows) + ';',
    ]
    return '\n'.join(out) + '\n'


def client_revert(name):
    return '\n'.join([
        '-- revert_%s.sql' % name,
        '-- Removes the item_dbc rows of the bond items %d to %d. item_template is not touched (it belongs to mod-tofu-exchange).' % (UNMATURED_FIRST, ITEM_LAST),
        '-- Schema: acore_world. Remove %s.sql from sql/db_world first and take it out of build_patches.sh step 1e, then run this and restart the worldserver; then publish a patch release.' % name,
        '-- Check: SELECT COUNT(*) FROM acore_world.item_dbc WHERE ID BETWEEN %d AND %d; -- expected 0' % (UNMATURED_FIRST, ITEM_LAST),
        '',
        'DELETE FROM `item_dbc` WHERE `ID` BETWEEN %d AND %d;' % (UNMATURED_FIRST, ITEM_LAST),
    ]) + '\n'


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', newline='\n', encoding='utf-8') as f:
        f.write(text)
    print('wrote', path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--module', required=True)
    ap.add_argument('--internal')
    ap.add_argument('--client-file', default='tofu_2026_12_08_02_bond_client_items')
    args = ap.parse_args()
    write(os.path.join(args.module, 'data/sql/db-world/updates', MODULE_FILE + '.sql'), module_sql())
    write(os.path.join(args.module, 'sql-revert/db-world', 'revert_' + MODULE_FILE + '.sql'), module_revert())
    if args.internal:
        write(os.path.join(args.internal, 'sql/db_world', args.client_file + '.sql'), client_sql(args.client_file))
        write(os.path.join(args.internal, 'sql/revert/db_world', 'revert_' + args.client_file + '.sql'), client_revert(args.client_file))


if __name__ == '__main__':
    main()
