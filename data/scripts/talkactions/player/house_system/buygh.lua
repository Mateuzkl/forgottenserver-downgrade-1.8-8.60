local talkaction = TalkAction("!buygh")

function talkaction.onSay(player, words, param)
    return HousePurchase.atDoor(player, true)
end

talkaction:register()
