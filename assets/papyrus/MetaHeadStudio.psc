Scriptname MetaHeadStudio Hidden

; Papyrus interface revision. Capability bits match the public C header.
Int Function GetVersion() Global Native
Int Function GetCapabilities() Global Native
; Changes on load, main menu, new game and process restart.
String Function GetSessionId() Global Native

; Positive ticket = accepted. Negative result = immediate negative MHS_Status.
; Subscribe to MetaHeadStudio_RequestComplete before submitting.
Int Function Submit(Int operation, Int actorId = 0, String pack = "", Int part = 0, String key = "", Int index = 0) Global Native

; status, signed actor FormID, pack, part key, display name, catalog count,
; assigned, geometry active, material active. An unknown ticket yields an empty array.
String[] Function ReadResult(Int ticket) Global Native
