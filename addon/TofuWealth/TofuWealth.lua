-- Tofu Wealth: Guild Wealth Info for the guild bank frame (Tofu Worldview, server module mod-tofu-exchange, src/tofu_exchange_wealth.cpp).
-- An addon only sees the logged-in character, so every number comes from the server. When the guild bank opens, the addon sends "tofuwealth hello" on the core's addon command channel (prefix "AzerothCore", opcode "i", a 4-character counter, whispered to yourself). The server answers "ON" with the hidden prefix "TofuWealth" only while TofuExchange.WealthInfo.Enable is on; with no answer within HELLO_TIMEOUT seconds the button stays hidden.
-- Opening the window or pressing Refresh sends "tofuwealth get". The server answers with one row per message: S (start), C (one per character), B (one per unmatured bond), M (one per membership), E (end, with the row counts), or WAIT <seconds> / NOGUILD. The rows' fields are documented in the server file. Totals, modes, and lists are computed here, so changing the mode or a list never asks the server again.

local PREFIX = "TofuWealth"
local COMMAND_PREFIX = "AzerothCore"
local HELLO_TIMEOUT = 3
local BUTTON_POS = { 24, 34 }          -- bottom left of GuildBankFrame, just above "Available Amount:" (GuildBankMoneyLimitLabel at 26, 16, 13 high)

local ISSUERS = { [0] = "Kirin Tor", [1] = "Steamwheedle", [2] = "Venture Co." }
-- Box tooltips, in box order (Gold, Investments, Inventory, Listed Inventory, Receivables).
local BOX_TIPS = {
  "The gold carried by all characters, plus the gold in the guild bank.",
  "The bonds carried by all characters, plus bond certificates and Steamwheedle Doubloons. Counts bags, bank, mail, and the guild bank. Stored values bonds at face; Projected at their expected payout.",
  "Only the junk (gray) items carried by all characters, at their vendor price. Counts bags, bank, mail, and the guild bank. Trade goods, gear, and other items are not counted.",
  "The auction house postings of all characters, after the auction house cut. Stored counts current bids only; Projected counts buyouts.",
  "The gold sitting in the mailbox for all characters. Cash-on-delivery charges are not counted.",
}
-- Liability box tooltips (Loans, Subscriptions).
local DEBT_TIPS = {
  "The Blackwater Lending loans still owed by all characters.",
  "The next weekly payment of every active Repair Rebate Club and Spirit Express subscription. A canceled one owes nothing. Counted in Projected only.",
}
local PRODUCTS = { "Repair Rebate Club", "Spirit Express" }
local SUBS_TIP = "What each character pays Gizzlo next: one weekly payment per active subscription, never more than one. A subscription whose week ends while the character is offline pauses, and renews at the next login. A canceled one owes nothing."
local GRAY = "|cffa8a8ad"
local JAMBA_TIP = "The gold this character keeps on hand, set in Jamba-Trade (\"Adjust Toon Money While Visiting The Guild Bank\" and \"Amount of Gold\"). At the guild bank, gold above it is deposited and a shortfall is withdrawn, so a character sitting exactly at this amount has nothing spare. \"Off\" means the character has no Jamba keep set."

local GOLD_ICON = "|TInterface\\MoneyFrame\\UI-GoldIcon:0:0:2:0|t"
local SILVER_ICON = "|TInterface\\MoneyFrame\\UI-SilverIcon:0:0:2:0|t"
local COPPER_ICON = "|TInterface\\MoneyFrame\\UI-CopperIcon:0:0:2:0|t"

local counter = 0
local enabled = false
local helloAt = nil                   -- GetTime() of the last unanswered "hello"
local button, window
local building = nil                   -- snapshot being received
local data = nil                       -- last complete snapshot
local status = ""
local projected = false                -- Mode: Stored (false) or Projected (true)
local showAll = { gold = false, auctions = false, mail = false }
local showHolders = false
local showSubs = false
local openSubs = {}                     -- character name: true while its own subscription list is open
local hideAtKeep = true

local function SendCommand(text)
  counter = (counter % 9999) + 1
  SendAddonMessage(COMMAND_PREFIX, string.format("i%04d%s", counter, text), "WHISPER", UnitName("player"))
end

local function Commas(n)
  local s = tostring(n)
  local out = s:reverse():gsub("(%d%d%d)", "%1,"):reverse()
  if out:sub(1, 1) == "," then out = out:sub(2) end
  return out
end

-- 224475181 copper as "22,447g 51s 81c" (with coin icons in place of g, s, and c).
local function Money(copper)
  copper = math.floor(copper or 0)
  local gold = math.floor(copper / 10000)
  local silver = math.floor((copper % 10000) / 100)
  local c = copper % 100
  return Commas(gold) .. GOLD_ICON .. " " .. silver .. SILVER_ICON .. " " .. c .. COPPER_ICON
end

local function Duration(seconds)
  seconds = seconds or 0
  if seconds <= 0 then return "now" end
  local d = math.floor(seconds / 86400)
  local h = math.floor((seconds % 86400) / 3600)
  local m = math.floor((seconds % 3600) / 60)
  if d >= 10 then return d .. "d" end
  if d >= 1 then return d .. "d " .. h .. "h" end
  if h >= 1 then return h .. "h " .. m .. "m" end
  return math.max(m, 1) .. "m"
end

local function Split(text)
  local t = {}
  for word in text:gmatch("%S+") do t[#t + 1] = word end
  return t
end

-- Totals of a complete snapshot in the current mode.
local function Totals(d)
  local t = { gold = d.bank.gold, goods = d.bank.goods, notes = d.bank.notes, certs = d.bank.certs, auctions = 0, mail = 0, loans = 0, subs = 0, bondFace = 0, bondEV = 0 }
  for _, c in ipairs(d.chars) do
    t.gold = t.gold + c.gold
    t.goods = t.goods + c.goods
    t.notes = t.notes + c.notes
    t.certs = t.certs + c.certs
    t.auctions = t.auctions + (projected and c.aucProjected or c.aucStored)
    t.mail = t.mail + c.mailGold
    t.loans = t.loans + c.debt
  end
  for _, b in ipairs(d.bonds) do
    t.bondFace = t.bondFace + b.face
    t.bondEV = t.bondEV + b.ev
  end
  if projected then
    for _, m in ipairs(d.subs) do t.subs = t.subs + m.due end
  end
  t.debt = t.loans + t.subs
  t.financial = (projected and t.bondEV or t.bondFace) + t.certs + t.notes
  t.assets = t.gold + t.financial + t.goods + t.auctions + t.mail
  t.netWorth = t.assets - t.debt
  return t
end

---------------------------------------------------------------------------------------------------
-- Window
---------------------------------------------------------------------------------------------------

local WIDTH, HEIGHT = 760, 576
local BOX_W = 140
local RIGHT = 690                       -- right edge of every section's gold column and Expand button (the body is 700 wide)

local fontPool, fontUsed = {}, 0
local widgetPool = {}
local content, scroll

local function Text(x, y, text, width, justify, font)
  fontUsed = fontUsed + 1
  local fs = fontPool[fontUsed]
  if not fs then
    fs = content:CreateFontString(nil, "OVERLAY")
    fontPool[fontUsed] = fs
  end
  fs:SetFontObject(font or GameFontHighlightSmall)
  fs:ClearAllPoints()
  fs:SetPoint("TOPLEFT", content, "TOPLEFT", x, y)
  fs:SetWidth(width or 0)
  fs:SetJustifyH(justify or "LEFT")
  fs:SetText(text)
  fs:Show()
  return fs
end

local function Tip(owner, text)
  owner:SetScript("OnEnter", function(self)
    GameTooltip:SetOwner(self, "ANCHOR_RIGHT")
    GameTooltip:SetText(text, 1, 1, 1, 1, true)
    GameTooltip:Show()
  end)
  owner:SetScript("OnLeave", function() GameTooltip:Hide() end)
end

-- A small "(?)" hover area at a position in the body.
local function HelpMark(key, x, y, text)
  local f = widgetPool[key]
  if not f then
    f = CreateFrame("Frame", nil, content)
    f:SetWidth(18); f:SetHeight(12)
    f:EnableMouse(true)
    f.label = f:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
    f.label:SetPoint("LEFT")
    f.label:SetText("(?)")
    widgetPool[key] = f
  end
  Tip(f, text)
  f:ClearAllPoints()
  f:SetPoint("TOPLEFT", content, "TOPLEFT", x, y)
  f:Show()
  return f
end

local function BodyButton(key, x, y, width, label, onClick)
  local b = widgetPool[key]
  if not b then
    b = CreateFrame("Button", nil, content, "UIPanelButtonTemplate")
    b:SetHeight(18)
    widgetPool[key] = b
  end
  b:SetWidth(width)
  b:SetText(label)
  b:SetScript("OnClick", onClick)
  b:ClearAllPoints()
  b:SetPoint("TOPLEFT", content, "TOPLEFT", x, y)
  b:Show()
  return b
end

local function BodyCheck(key, x, y, label, checked, onClick)
  local c = widgetPool[key]
  if not c then
    c = CreateFrame("CheckButton", nil, content, "UICheckButtonTemplate")
    c:SetWidth(20); c:SetHeight(20)
    c.label = c:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    c.label:SetPoint("LEFT", c, "RIGHT", 2, 0)
    widgetPool[key] = c
  end
  c.label:SetText(label)
  c:SetChecked(checked)
  c:SetScript("OnClick", onClick)
  c:ClearAllPoints()
  c:SetPoint("TOPLEFT", content, "TOPLEFT", x, y)
  c:Show()
  return c
end

-- A small +/- button with a character's name, for a row that opens its own list.
local function RowToggle(key, x, y, width, label, open, onClick)
  local b = widgetPool[key]
  if not b then
    b = CreateFrame("Button", nil, content)
    b:SetHeight(14)
    b.icon = b:CreateTexture(nil, "ARTWORK")
    b.icon:SetWidth(14); b.icon:SetHeight(14)
    b.icon:SetPoint("LEFT")
    b.label = b:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    b.label:SetPoint("LEFT", b.icon, "RIGHT", 4, 0)
    b:SetHighlightTexture("Interface\\QuestFrame\\UI-QuestTitleHighlight", "ADD")
    widgetPool[key] = b
  end
  b:SetWidth(width)
  b.icon:SetTexture(open and "Interface\\Buttons\\UI-MinusButton-Up" or "Interface\\Buttons\\UI-PlusButton-Up")
  b.label:SetText(label)
  b:SetScript("OnClick", onClick)
  b:ClearAllPoints()
  b:SetPoint("TOPLEFT", content, "TOPLEFT", x, y + 2)
  b:Show()
  return b
end

local Render

-- One table: header row, then rows; columns = { { title, x, width, justify }, ... }. A cell may be a function(x, y, width) that draws itself. Returns the new y.
local function Table(y, columns, rows)
  for _, col in ipairs(columns) do
    Text(col[2], y, col[1], col[3], col[4], GameFontNormalSmall)
  end
  y = y - 16
  if #rows == 0 then
    Text(columns[1][2], y, "None.", 200, "LEFT", GameFontDisableSmall)
    return y - 16
  end
  for _, row in ipairs(rows) do
    for i, col in ipairs(columns) do
      local cell = row[i] or ""
      if type(cell) == "function" then
        cell(col[2], y, col[3])
      else
        Text(col[2], y, cell, col[3], col[4])
      end
    end
    y = y - 14
  end
  return y - 4
end

local function Section(y, title)
  local heading = Text(8, y, title, 400, "LEFT", GameFontNormal)
  return y - 20, heading
end

local function SortedBy(list, key)
  local copy = {}
  for i, v in ipairs(list) do copy[i] = v end
  table.sort(copy, function(a, b)
    local av, bv = key(a), key(b)
    if av ~= bv then return av > bv end
    return a.name < b.name
  end)
  return copy
end

local function AccountOf(d, name)
  if name == "-" then return "" end
  for _, c in ipairs(d.chars) do
    if c.name == name then return c.account end
  end
  return "?"
end

-- "2d 4h" until the next payment; a paused subscription waits for the login, and a canceled one only runs out.
local function RenewText(m)
  if not m.renews then return GRAY .. "canceled, ends in " .. Duration(m.secondsLeft) .. "|r" end
  if m.secondsLeft <= 0 then return "at next login" end
  return Duration(m.secondsLeft)
end

-- 6. Liabilities (Subscriptions), Projected only: a row per product, and with Expand a row per character, each with its own list.
local function RenderSubscriptions(d, y)
  local heading
  y, heading = Section(y - 6, "Liabilities (Subscriptions)")
  HelpMark("subsTip", 8 + heading:GetStringWidth() + 6, y + 20, SUBS_TIP)
  BodyButton("subsAll", RIGHT - 90, y + 20, 90, showSubs and "Collapse" or "Expand", function() showSubs = not showSubs; Render() end)

  local count, due, total = { 0, 0 }, { 0, 0 }, 0
  local people, byName = {}, {}
  local sorted = SortedBy(d.subs, function(m) return -m.secondsLeft end)
  for _, m in ipairs(sorted) do
    count[m.product] = (count[m.product] or 0) + 1
    due[m.product] = (due[m.product] or 0) + m.due
    total = total + m.due
    local person = byName[m.name]
    if not person then
      person = { name = m.name, due = 0, subs = {} }
      byName[m.name] = person
      people[#people + 1] = person
    end
    person.due = person.due + m.due
    person.subs[#person.subs + 1] = m
  end
  local rows = {}
  for product, label in ipairs(PRODUCTS) do
    rows[product] = { tostring(product), label, tostring(count[product]), Money(due[product]) }
  end
  rows[#rows + 1] = { "", "Total", tostring(#d.subs), Money(total) }
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Subscription", 40, 260, "LEFT" }, { "Subscribers", 290, 80, "RIGHT" }, { "Projected (due)", RIGHT - 200, 200, "RIGHT" } }, rows)
  if not showSubs then return y end

  rows = {}
  for i, person in ipairs(people) do
    local open = openSubs[person.name]
    rows[#rows + 1] = {
      tostring(i),
      function(x, rowY, width)
        RowToggle("sub:" .. person.name, x, rowY, width, person.name, open, function() openSubs[person.name] = not openSubs[person.name]; Render() end)
      end,
      AccountOf(d, person.name), tostring(#person.subs), open and "" or RenewText(person.subs[1]), Money(person.due),
    }
    if open then
      for _, m in ipairs(person.subs) do
        rows[#rows + 1] = { "", "", "", "|cffe0c878" .. (PRODUCTS[m.product] or "?") .. "|r", RenewText(m), Money(m.due) }
      end
    end
  end
  return Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 140, "LEFT" }, { "Account", 185, 90, "LEFT" }, { "Subscriptions", 280, 130, "LEFT" }, { "Renews in", 410, 150, "RIGHT" }, { "Projected (due)", RIGHT - 120, 120, "RIGHT" } }, rows)
end

-- The hover text of Total Assets and Liabilities: each box, then the sum.
local function SumTip(owner, title, lines, totalLabel, total, note)
  GameTooltip:SetOwner(owner, "ANCHOR_NONE")
  GameTooltip:ClearAllPoints()
  GameTooltip:SetPoint("TOPLEFT", owner, "BOTTOMLEFT", 0, -4)
  GameTooltip:AddLine(title)
  for i, line in ipairs(lines) do
    GameTooltip:AddDoubleLine((i > 1 and "+ " or "") .. line[1], line[2], 1, 1, 1, 1, 1, 1)
  end
  GameTooltip:AddDoubleLine("= " .. totalLabel, Money(total), 1, 0.82, 0, 1, 1, 1)
  GameTooltip:AddLine(note, 0.77, 0.77, 0.79, true)
  GameTooltip:Show()
end

local function AssetsTip(owner)
  if not data then return end
  local t = Totals(data)
  SumTip(owner, "How Total Assets adds up", { { "Gold", Money(t.gold) }, { "Investments", Money(t.financial) }, { "Inventory", Money(t.goods) }, { "Listed Inventory", Money(t.auctions) }, { "Receivables", Money(t.mail) } }, "Total Assets", t.assets,
    projected and "Projected: bonds at their expected payout, auctions at their buyout." or "Stored: bonds at face value, auctions at their current bids.")
end

local function LiabilitiesTip(owner)
  if not data then return end
  local t = Totals(data)
  SumTip(owner, "How Liabilities adds up", { { "Loans", Money(t.loans) }, { "Subscriptions", projected and Money(t.subs) or GRAY .. "Projected only|r" } }, "Liabilities", t.debt,
    projected and "Loans: what is still owed. Subscriptions: the next weekly payment of each active one." or "Loans: what is still owed. Subscriptions are not counted in Stored.")
end

Render = function()
  if not window or not window:IsShown() then return end
  for i = 1, fontUsed do fontPool[i]:Hide() end
  fontUsed = 0
  for _, w in pairs(widgetPool) do w:Hide() end

  window.modeButton:SetText(projected and "Mode: Projected" or "Mode: Stored")
  local guildName = GetGuildInfo("player") or "?"
  window.title:SetText("Guild Wealth of " .. guildName)

  local d = data
  if not d then
    window.subtitle:SetText(status ~= "" and status or "Loading...")
    window.total:SetText("")
    window.sums:Hide()
    for _, box in ipairs(window.boxes) do box.value:SetText("") end
    for _, box in ipairs(window.debts) do box.value:SetText("") end
    content:SetHeight(20)
    return
  end
  local stamp = date("%H:%M:%S", d.asOf)
  window.subtitle:SetText("as of " .. stamp .. " \194\183 " .. d.members .. " members" .. (status ~= "" and ("   " .. status) or ""))

  local t = Totals(d)
  window.total:SetText((t.netWorth < 0 and "-" or "") .. Money(math.abs(t.netWorth)))
  window.assets:SetLabel("Total Assets " .. Money(t.assets))
  window.liabilities:SetLabel("Liabilities " .. Money(t.debt))
  window.sums:SetWidth(window.assets:GetWidth() + 30 + window.liabilities:GetWidth())
  window.sums:Show()
  window.boxes[1].value:SetText(Money(t.gold))
  window.boxes[2].value:SetText(Money(t.financial))
  window.boxes[3].value:SetText(Money(t.goods))
  window.boxes[4].value:SetText(Money(t.auctions))
  window.boxes[5].value:SetText(Money(t.mail))
  window.debts[1].value:SetText(Money(t.loans))
  window.debts[2].value:SetText(projected and Money(t.subs) or GRAY .. "Projected only|r")

  local y = -4

  -- 1. Gold (held by characters); the Jamba checkbox sits on the heading line.
  y = Section(y, "Gold")
  BodyButton("goldAll", RIGHT - 90, y + 20, 90, showAll.gold and "Collapse" or "Expand", function() showAll.gold = not showAll.gold; Render() end)
  BodyCheck("keepCheck", 50, y + 24, "Hide characters at Jamba-kept limit", hideAtKeep, function(self) hideAtKeep = self:GetChecked() and true or false; Render() end)
  local goldRows = {}
  for _, c in ipairs(SortedBy(d.chars, function(c) return c.gold end)) do
    local include = not (hideAtKeep and c.keep >= 0 and c.gold == c.keep)
    if showAll.gold then
      include = include and c.gold > 0
    else
      include = include and #goldRows < 5
    end
    if include then
      goldRows[#goldRows + 1] = { tostring(#goldRows + 1), c.name, c.account, c.keep >= 0 and Money(c.keep) or "off", Money(c.gold) }
    end
  end
  HelpMark("jambaTip", 442, y, JAMBA_TIP)
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 120, "LEFT" }, { "Account", 165, 120, "LEFT" }, { "Jamba kept", 290, 150, "RIGHT" }, { "Gold", RIGHT - 170, 170, "RIGHT" } }, goldRows)

  -- 2. Investments (Bonds)
  y = Section(y - 6, "Investments (Bonds)")
  BodyButton("holders", RIGHT - 90, y + 20, 90, showHolders and "Collapse" or "Expand", function() showHolders = not showHolders; Render() end)
  local held, value = { [0] = 0, 0, 0 }, { [0] = 0, 0, 0 }
  for _, b in ipairs(d.bonds) do
    held[b.term] = (held[b.term] or 0) + 1
    value[b.term] = (value[b.term] or 0) + (projected and b.ev or b.face)
  end
  local certs = t.certs
  local bondRows = {}
  local bondTotal = 0
  for term = 0, 2 do
    bondRows[#bondRows + 1] = { tostring(term + 1), ISSUERS[term], tostring(held[term]), Money(value[term]) }
    bondTotal = bondTotal + value[term]
  end
  bondRows[#bondRows + 1] = { "4", "Certificates (matured, defaulted, worthless)", "", Money(certs) }
  bondRows[#bondRows + 1] = { "5", "Steamwheedle Doubloons", "", Money(t.notes) }
  bondRows[#bondRows + 1] = { "", "Total", tostring(#d.bonds), Money(bondTotal + certs + t.notes) }
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Bond", 40, 260, "LEFT" }, { "Held", 300, 60, "RIGHT" }, { projected and "Projected (EV)" or "Stored (face)", RIGHT - 200, 200, "RIGHT" } }, bondRows)
  if showHolders then
    -- One row per character, issuer, value (face of one bond), and shown time left, soonest first; bonds alike in all four share a row and add up.
    local groups, byKey = {}, {}
    for _, b in ipairs(SortedBy(d.bonds, function(b) return -b.secondsLeft end)) do
      local left = Duration(b.secondsLeft)
      local key = b.name .. "|" .. b.term .. "|" .. b.face .. "|" .. left
      local g = byKey[key]
      if not g then
        g = { bond = b, left = left, count = 0, value = 0 }
        byKey[key] = g
        groups[#groups + 1] = g
      end
      g.count = g.count + 1
      g.value = g.value + (projected and b.ev or b.face)
    end
    local holderRows = {}
    for i, g in ipairs(groups) do
      local b = g.bond
      holderRows[i] = { tostring(i), b.name == "-" and "Guild bank" or b.name, AccountOf(d, b.name), ISSUERS[b.term], Commas(math.floor(b.face / 10000)) .. GOLD_ICON, tostring(g.count), g.left, Money(g.value) }
    end
    y = Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 120, "LEFT" }, { "Account", 165, 100, "LEFT" }, { "Bond", 270, 85, "LEFT" }, { "Value", 355, 75, "RIGHT" }, { "Bond Count", 435, 70, "RIGHT" }, { "Matures in", 510, 65, "RIGHT" }, { projected and "Projected (EV)" or "Stored (face)", RIGHT - 115, 115, "RIGHT" } }, holderRows)
  end

  -- 3. Listed Inventory (Auction House)
  y = Section(y - 6, "Listed Inventory (Auction House)")
  BodyButton("aucAll", RIGHT - 90, y + 20, 90, showAll.auctions and "Collapse" or "Expand", function() showAll.auctions = not showAll.auctions; Render() end)
  local aucRows = {}
  local aucValue = function(c) return projected and c.aucProjected or c.aucStored end
  for _, c in ipairs(SortedBy(d.chars, aucValue)) do
    if c.auctions > 0 and (showAll.auctions or #aucRows < 3) then
      aucRows[#aucRows + 1] = { tostring(#aucRows + 1), c.name, c.account, tostring(c.auctions), Money(aucValue(c)) }
    end
  end
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 120, "LEFT" }, { "Account", 165, 120, "LEFT" }, { "Postings", 290, 70, "RIGHT" }, { projected and "Projected (buyouts)" or "Stored (bids)", RIGHT - 200, 200, "RIGHT" } }, aucRows)

  -- 4. Receivables (Mailbox)
  y = Section(y - 6, "Receivables (Mailbox)")
  BodyButton("mailAll", RIGHT - 90, y + 20, 90, showAll.mail and "Collapse" or "Expand", function() showAll.mail = not showAll.mail; Render() end)
  local mailRows = {}
  for _, c in ipairs(SortedBy(d.chars, function(c) return c.mailGold end)) do
    if c.mailGold > 0 and (showAll.mail or #mailRows < 3) then
      mailRows[#mailRows + 1] = { tostring(#mailRows + 1), c.name, c.account, tostring(c.letters), Money(c.mailGold) }
    end
  end
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 120, "LEFT" }, { "Account", 165, 120, "LEFT" }, { "Letters", 290, 70, "RIGHT" }, { "Gold in mail", RIGHT - 200, 200, "RIGHT" } }, mailRows)

  -- 5. Liabilities (Loans): Blackwater Lending loans still owed, every character with one.
  y = Section(y - 6, "Liabilities (Loans)")
  local debtRows = {}
  for _, c in ipairs(SortedBy(d.chars, function(c) return c.debt end)) do
    if c.debt > 0 then
      debtRows[#debtRows + 1] = { tostring(#debtRows + 1), c.name, c.account, Money(c.debt) }
    end
  end
  y = Table(y, { { "#", 12, 24, "LEFT" }, { "Character", 40, 120, "LEFT" }, { "Account", 165, 120, "LEFT" }, { "Owed", RIGHT - 200, 200, "RIGHT" } }, debtRows)

  if projected then y = RenderSubscriptions(d, y) end

  content:SetHeight(-y + 10)
end

local function Request()
  status = "Loading..."
  SendCommand("tofuwealth get")
  Render()
end

local function CreateWindow()
  window = CreateFrame("Frame", "TofuWealthFrame", UIParent)
  window:SetWidth(WIDTH); window:SetHeight(HEIGHT)
  window:SetPoint("CENTER")
  window:SetFrameStrata("DIALOG")
  window:SetBackdrop({ bgFile = "Interface\\ChatFrame\\ChatFrameBackground", edgeFile = "Interface\\DialogFrame\\UI-DialogBox-Border", tile = true, tileSize = 32, edgeSize = 32, insets = { left = 11, right = 12, top = 12, bottom = 11 } })
  window:SetBackdropColor(0.06, 0.06, 0.07, 1)   -- solid: nothing behind shows through
  window:EnableMouse(true)
  window:SetMovable(true)
  window:RegisterForDrag("LeftButton")
  window:SetScript("OnDragStart", window.StartMoving)
  window:SetScript("OnDragStop", window.StopMovingOrSizing)
  window:Hide()
  tinsert(UISpecialFrames, "TofuWealthFrame")

  window.title = window:CreateFontString(nil, "OVERLAY", "GameFontNormalLarge")
  window.title:SetPoint("TOPLEFT", 20, -18)

  local close = CreateFrame("Button", nil, window, "UIPanelCloseButton")
  close:SetPoint("TOPRIGHT", -6, -6)

  local refresh = CreateFrame("Button", nil, window, "UIPanelButtonTemplate")
  refresh:SetWidth(80); refresh:SetHeight(20)
  refresh:SetPoint("RIGHT", close, "LEFT", -4, 0)
  refresh:SetText("Refresh")
  refresh:SetScript("OnClick", Request)

  local mode = CreateFrame("Button", nil, window, "UIPanelButtonTemplate")
  mode:SetWidth(130); mode:SetHeight(20)
  mode:SetPoint("RIGHT", refresh, "LEFT", -6, 0)
  mode:SetScript("OnClick", function() projected = not projected; Render() end)
  window.modeButton = mode

  window.subtitle = window:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
  window.subtitle:SetPoint("TOPLEFT", 20, -40)

  -- Net worth bar: value centered, "Net Worth" right-aligned; Total Assets and Liabilities on the line under it.
  local bar = CreateFrame("Frame", nil, window)
  bar:SetPoint("TOPLEFT", 16, -58)
  bar:SetPoint("TOPRIGHT", -16, -58)
  bar:SetHeight(30)
  bar:SetBackdrop({ bgFile = "Interface\\Tooltips\\UI-Tooltip-Background", edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border", tile = true, tileSize = 16, edgeSize = 12, insets = { left = 3, right = 3, top = 3, bottom = 3 } })
  bar:SetBackdropColor(0, 0, 0, 0.6)
  window.total = bar:CreateFontString(nil, "OVERLAY", "GameFontHighlightLarge")
  window.total:SetPoint("CENTER")
  local totalLabel = bar:CreateFontString(nil, "OVERLAY", "GameFontNormal")
  totalLabel:SetPoint("RIGHT", -10, 0)
  totalLabel:SetText("Net Worth")

  -- Under the bar, centered: Total Assets - Liabilities, each underlined and with a tooltip that shows its sum.
  local sums = CreateFrame("Frame", nil, window)
  sums:SetWidth(10); sums:SetHeight(14)
  sums:SetPoint("TOP", bar, "BOTTOM", 0, -2)
  window.sums = sums
  local function SumLabel(onEnter)
    local f = CreateFrame("Frame", nil, sums)
    f:SetHeight(14)
    f:EnableMouse(true)
    f.text = f:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
    f.text:SetPoint("LEFT")
    f.line = f:CreateTexture(nil, "ARTWORK")
    f.line:SetTexture(0.66, 0.66, 0.68, 0.7)
    f.line:SetHeight(1)
    f.line:SetPoint("BOTTOMLEFT", 0, -1)
    f.line:SetPoint("BOTTOMRIGHT", 0, -1)
    f.SetLabel = function(self, text)
      self.text:SetText(text)
      self:SetWidth(self.text:GetStringWidth())
    end
    f:SetScript("OnEnter", onEnter)
    f:SetScript("OnLeave", function() GameTooltip:Hide() end)
    return f
  end
  window.assets = SumLabel(AssetsTip)
  window.assets:SetPoint("LEFT")
  window.liabilities = SumLabel(LiabilitiesTip)
  window.liabilities:SetPoint("RIGHT")
  local minus = sums:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
  minus:SetPoint("LEFT", window.assets, "RIGHT", 0, 0)
  minus:SetWidth(30)
  minus:SetJustifyH("CENTER")
  minus:SetText("-")

  -- A row of boxes, each title with a "(?)" tooltip.
  local function BoxRow(titles, tips, y, width)
    local boxes = {}
    local gap = #titles > 1 and (WIDTH - 32 - #titles * width) / (#titles - 1) or 0
    for i, title in ipairs(titles) do
      local box = CreateFrame("Frame", nil, window)
      box:SetWidth(width); box:SetHeight(44)
      box:SetPoint("TOPLEFT", 16 + (i - 1) * (width + gap), y)
      box:SetBackdrop({ bgFile = "Interface\\Tooltips\\UI-Tooltip-Background", edgeFile = "Interface\\Tooltips\\UI-Tooltip-Border", tile = true, tileSize = 16, edgeSize = 12, insets = { left = 3, right = 3, top = 3, bottom = 3 } })
      box:SetBackdropColor(0, 0, 0, 0.4)
      box.label = box:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
      box.label:SetPoint("TOP", -10, -7)
      box.label:SetText(title)
      box.value = box:CreateFontString(nil, "OVERLAY", "GameFontHighlightSmall")
      box.value:SetPoint("BOTTOM", 0, 8)
      local mark = CreateFrame("Frame", nil, box)
      mark:SetWidth(18); mark:SetHeight(12)
      mark:SetPoint("LEFT", box.label, "RIGHT", 2, 0)
      mark:EnableMouse(true)
      local q = mark:CreateFontString(nil, "OVERLAY", "GameFontNormalSmall")
      q:SetPoint("LEFT")
      q:SetText("(?)")
      Tip(mark, tips[i])
      boxes[i] = box
    end
    return boxes
  end
  -- The five assets, and under them the two liabilities across the same width.
  window.boxes = BoxRow({ "Gold", "Investments", "Inventory", "Listed Inventory", "Receivables" }, BOX_TIPS, -110, BOX_W)
  window.debts = BoxRow({ "Loans", "Subscriptions" }, DEBT_TIPS, -160, (WIDTH - 32 - 7) / 2)

  scroll = CreateFrame("ScrollFrame", "TofuWealthScroll", window, "UIPanelScrollFrameTemplate")
  scroll:SetPoint("TOPLEFT", 16, -212)
  scroll:SetPoint("BOTTOMRIGHT", -36, 16)
  content = CreateFrame("Frame", nil, scroll)
  content:SetWidth(WIDTH - 60); content:SetHeight(20)
  scroll:SetScrollChild(content)

  window:SetScript("OnShow", function() Request() end)
end

local function ToggleWindow()
  if not window then CreateWindow() end
  if window:IsShown() then window:Hide() else window:Show() end
end

local function CreateButton()
  if button or not GuildBankFrame then return end
  button = CreateFrame("Button", "TofuWealthButton", GuildBankFrame, "UIPanelButtonTemplate")
  button:SetWidth(110); button:SetHeight(21)
  button:SetPoint("BOTTOMLEFT", GuildBankFrame, "BOTTOMLEFT", BUTTON_POS[1], BUTTON_POS[2])
  button:SetText("Guild Wealth")
  button:SetScript("OnClick", ToggleWindow)
  Tip(button, "Guild Wealth: the net worth of every member of the guild.")
  if enabled then button:Show() else button:Hide() end
end

---------------------------------------------------------------------------------------------------
-- Server messages
---------------------------------------------------------------------------------------------------

local function OnMessage(text)
  local f = Split(text)
  local kind = f[1]
  if kind == "ON" then
    enabled = true
    helloAt = nil
    if button then button:Show() end
  elseif kind == "WAIT" then
    status = "Refresh available in " .. (f[2] or "?") .. "s."
    Render()
  elseif kind == "NOGUILD" then
    data = nil
    status = "You are not in a guild."
    Render()
  elseif kind == "S" then
    building = { id = f[2], asOf = tonumber(f[3]) or time(), members = tonumber(f[4]) or 0,
      bank = { gold = tonumber(f[5]) or 0, goods = tonumber(f[6]) or 0, notes = tonumber(f[7]) or 0, certs = tonumber(f[8]) or 0 },
      chars = {}, bonds = {}, subs = {} }
  elseif kind == "C" and building and f[2] == building.id then
    building.chars[#building.chars + 1] = { name = f[3], account = f[4], gold = tonumber(f[5]) or 0, keep = tonumber(f[6]) or -1, goods = tonumber(f[7]) or 0, notes = tonumber(f[8]) or 0, certs = tonumber(f[9]) or 0,
      auctions = tonumber(f[10]) or 0, aucStored = tonumber(f[11]) or 0, aucProjected = tonumber(f[12]) or 0, letters = tonumber(f[13]) or 0, mailGold = tonumber(f[14]) or 0, debt = tonumber(f[15]) or 0 }
  elseif kind == "B" and building and f[2] == building.id then
    building.bonds[#building.bonds + 1] = { name = f[3], term = tonumber(f[4]) or 0, face = tonumber(f[5]) or 0, ev = tonumber(f[6]) or 0, secondsLeft = tonumber(f[7]) or 0 }
  elseif kind == "M" and building and f[2] == building.id then
    building.subs[#building.subs + 1] = { name = f[3], product = tonumber(f[4]) or 0, due = tonumber(f[5]) or 0, secondsLeft = tonumber(f[6]) or 0, renews = f[7] == "1" }
  elseif kind == "E" and building and f[2] == building.id then
    if #building.chars + #building.bonds == (tonumber(f[3]) or -1) and #building.subs == (tonumber(f[4]) or 0) then
      data = building
      status = ""
    else
      status = "Some rows were lost; press Refresh."
    end
    building = nil
    Render()
  end
end

local events = CreateFrame("Frame")
events:RegisterEvent("ADDON_LOADED")
events:RegisterEvent("GUILDBANKFRAME_OPENED")
events:RegisterEvent("CHAT_MSG_ADDON")
events:SetScript("OnEvent", function(self, event, arg1, arg2, arg3, arg4)
  if event == "ADDON_LOADED" then
    if arg1 == "Blizzard_GuildBankUI" then CreateButton() end
  elseif event == "GUILDBANKFRAME_OPENED" then
    CreateButton()
    helloAt = GetTime()
    SendCommand("tofuwealth hello")
  elseif event == "CHAT_MSG_ADDON" then
    if arg1 == PREFIX and arg4 == UnitName("player") then
      OnMessage(arg2 or "")
    end
  end
end)

-- The guild bank UI loads on demand, so the frame may not exist at GUILDBANKFRAME_OPENED; retry the button until it does. Every opening asks "hello" again: with no "ON" within HELLO_TIMEOUT the feature counts as off and the button hides.
events:SetScript("OnUpdate", function()
  if not button and GuildBankFrame then CreateButton() end
  if helloAt and GetTime() - helloAt > HELLO_TIMEOUT then
    helloAt = nil
    enabled = false
    if button then button:Hide() end
  end
end)
