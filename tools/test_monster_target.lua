-- Execute the actual compat wrapper, without loading an unrelated live datapack.
local file = assert(io.open("data/lib/compat/compat.lua", "r"))
local body = assert(file:read("a"):match("(function doSetMonsterTarget.-doMonsterSetTarget = doSetMonsterTarget)"))
file:close()
local selected, allowed, master
local victim = {}
local monster = {
	getMaster = function() return master end,
	selectTarget = function(_, target)
		assert(target == victim, "the target must not resolve to the caller")
		selected = selected + 1
		return allowed
	end,
}
local api = {
	Monster = function(id) if id == 1 then return monster end end,
	Creature = function(id) if id == 2 then return victim end end,
}
assert(load(body, "compat", "t", api))()
assert(api.doMonsterSetTarget == api.doSetMonsterTarget)
selected = 0
assert(api.doSetMonsterTarget(0, 2) == false)
assert(api.doSetMonsterTarget(1, 9) == false)
master = {}
assert(api.doSetMonsterTarget(1, 2) == true and selected == 0)
master = nil
allowed = false
assert(api.doSetMonsterTarget(1, 2) == false and selected == 1)
allowed = true
assert(api.doMonsterSetTarget(1, 2) == true and selected == 2)
allowed = nil
assert(api.doMonsterSetTarget(1, 2) == false and selected == 3)
print("monster target compatibility OK")
