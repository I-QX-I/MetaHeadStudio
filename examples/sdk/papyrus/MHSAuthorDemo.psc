Scriptname MHSAuthorDemo extends Quest

Int ticket
String session

; StartQuest MHSAuthorDemo, then call these methods with cqf from the console.
; Decimal 20 is the player. Supply your own NPC reference ID or pack/part keys.
Function Equip(Int actorId, String pack)
    Send(4, actorId, pack, "")
EndFunction

Function Borrow(Int actorId, String qualifiedHair)
    Send(6, actorId, "", qualifiedHair)
EndFunction

Function Inspect(Int actorId)
    Send(3, actorId, "", "")
EndFunction

Function Restore(Int actorId)
    Send(5, actorId, "", "")
EndFunction

Function ListHair(String pack, Int index = 0)
    Send(2, 0, pack, "", index)
EndFunction

Function Send(Int operation, Int actorId, String pack, String key, Int index = 0)
    If session != MetaHeadStudio.GetSessionId()
        ResetDemo()
    EndIf
    session = MetaHeadStudio.GetSessionId()
    RegisterForModEvent("MetaHeadStudio_RequestComplete", "OnMetaHeadResult")
    If ticket > 0
        Debug.Notification("MetaHead demo: wait for the current request, or call ResetDemo")
        Return
    EndIf
    ticket = MetaHeadStudio.Submit(operation, actorId, pack, 0, key, index)
    If ticket <= 0
        Debug.Notification("MetaHead rejected: " + ticket)
        ResetDemo()
    EndIf
EndFunction

Function OnMetaHeadResult(String eventName, String strArg, Float numArg, Form sender)
    If session != MetaHeadStudio.GetSessionId()
        ResetDemo()
        Return
    EndIf
    If ticket <= 0 || (strArg as Int) != ticket
        Return
    EndIf
    String[] result = MetaHeadStudio.ReadResult(ticket)
    If result.Length == 9
        Debug.Notification("MetaHead status " + result[0] + " / " + result[2] + " " + result[3])
        Debug.Trace("MetaHead demo actor=" + result[1] + " pack=" + result[2] + " key=" + result[3] + " name=" + result[4] + " total=" + result[5] + " assigned=" + result[6] + " geometry=" + result[7] + " material=" + result[8])
    EndIf
    ResetDemo()
EndFunction

Function ResetDemo()
    UnregisterForModEvent("MetaHeadStudio_RequestComplete")
    ticket = 0
    session = ""
EndFunction
