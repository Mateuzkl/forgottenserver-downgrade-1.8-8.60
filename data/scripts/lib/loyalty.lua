-- Titles and bonus tiers of the account loyalty system. This is the only place that defines
-- them: the server uses these tables for the bonus, Look, !loyalty, the ranking and the client.
-- Points must grow from one line to the next. Restart every world after a change.
-- See docs/loyalty.pt-BR.md.

Loyalty = {
	titles = {
		{points = 50, title = "Scout"},
		{points = 100, title = "Sentinel"},
		{points = 200, title = "Steward"},
		{points = 400, title = "Warden"},
		{points = 1000, title = "Squire"},
		{points = 2000, title = "Warrior"},
		{points = 3000, title = "Keeper"},
		{points = 4000, title = "Guardian"},
		{points = 5000, title = "Sage"},
		{points = 6000, title = "Savant"},
		{points = 7000, title = "Enlightened"}
	},
	-- Percent of the accumulated skill progress. loyaltyMaxBonusPercent in config.lua limits it.
	bonuses = {
		{points = 360, percent = 5},
		{points = 720, percent = 10},
		{points = 1080, percent = 15},
		{points = 1440, percent = 20},
		{points = 1800, percent = 25},
		{points = 2160, percent = 30},
		{points = 2520, percent = 35},
		{points = 2880, percent = 40},
		{points = 3240, percent = 45},
		{points = 3600, percent = 50}
	}
}

local ok, err = Game.setLoyaltyTiers(Loyalty.titles, Loyalty.bonuses)
if not ok then
	logError("[Loyalty] data/scripts/lib/loyalty.lua was not applied: " .. err)
end
