local talkaction = TalkAction("!buyhouse")

function talkaction.onSay(player, words, param)
    return HousePurchase.atDoor(player, false)
end

talkaction:register()
