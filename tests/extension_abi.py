"""Exercise the public C table from the archived DLL in a process without Skyrim."""
import ctypes as c

class Request(c.Structure):
    _fields_ = [(name,c.c_uint32) for name in ("size","operation","actor","index","part")] + [
        ("pack",c.c_char*65),("key",c.c_char*131)]
Complete=c.CFUNCTYPE(None,c.c_void_p,c.c_void_p)
Submit=c.CFUNCTYPE(c.c_uint32,c.POINTER(Request),Complete,c.c_void_p)
class API(c.Structure):
    _fields_=[("size",c.c_uint32),("version",c.c_uint32),("submit",Submit)]

def exercise_export(kernel,handle):
    address=kernel.GetProcAddress(handle,b"MetaHeadStudio_GetAPI")
    if not address: raise ValueError("Missing public SDK")
    discover=c.CFUNCTYPE(c.POINTER(API),c.c_uint32)(address)
    if discover(0) or discover(5): raise ValueError("Unsupported ABI published")
    table=discover(1).contents
    if table.size!=c.sizeof(API) or table.version!=1: raise ValueError("ABI table shape")
    calls=[]
    cb=Complete(lambda *_:calls.append(1))
    q=Request()
    def status(want):
        got=table.submit(c.byref(q),cb,None)
        if want!=got: raise ValueError(f"SDK {q.operation} returned {got}, expected {want}")
    status(1)
    q.size=c.sizeof(q); q.operation=1; status(2)
    q.operation=2; q.pack=b"../escape"; status(1)
    q.pack=b"default-male"; q.part=4; status(1)
    q.operation=3; q.part=0; status(1)
    q.actor=20; status(2)
    for q.operation in (4,5,6): status(2)
    if calls: raise ValueError("Rejected requests must not callback")
    Run=c.CFUNCTYPE(None,c.c_uint32,c.c_void_p)
    class Action(c.Structure):
        _fields_=[("size",c.c_uint32),("id",c.c_char*65),("label",c.c_char*256),("run",Run),("context",c.c_void_p)]
    Register=c.CFUNCTYPE(c.c_uint32,c.POINTER(Action),c.POINTER(c.c_uint64))
    Unregister=c.CFUNCTYPE(c.c_uint32,c.c_uint64)
    class API2(c.Structure):
        _fields_=[("base",API),("add",Register),("remove",Unregister)]
    v2=c.cast(discover(2),c.POINTER(API2)).contents
    if v2.base.size!=c.sizeof(v2) or v2.base.version!=2:raise ValueError("Action table layout")
    class API3(c.Structure):
        _fields_=[("v2",API2),("capabilities",c.c_uint64)]
    v3=c.cast(discover(3),c.POINTER(API3)).contents
    if v3.v2.base.size!=c.sizeof(v3) or v3.v2.base.version!=3 or v3.capabilities & 7 !=7:
        raise ValueError("Local part, explicit fit and actor material invalidation capabilities")
    q.operation=7; q.part=0; q.index=37; q.key=b"Trial.esp"; status(2)
    q.part=2; status(1)
    q.part=1; q.index=0; status(1)
    q.key=b""; status(2)
    q.operation=8; status(2)
    q.operation=9; q.actor=0; status(1)
    q.actor=0x14; status(2)
    callback=Run(lambda *_:calls.append(2))
    action=Action(c.sizeof(Action),b"test.inspect","查看角色".encode(),callback,None)
    handle=c.c_uint64()
    if v2.add(c.byref(action),c.byref(handle)) or not handle.value:raise ValueError("Register button")
    previous=handle.value
    if v2.add(c.byref(action),c.byref(handle))!=1 or handle.value:raise ValueError("Duplicate action")
    action.label=b"\xff"
    if v2.add(c.byref(action),c.byref(handle))!=1:raise ValueError("Invalid UTF-8 label")
    if v2.remove(previous) or v2.remove(previous)!=5 or calls:raise ValueError("Unregister action")
    class Subscription(c.Structure):
        _fields_=[("size",c.c_uint32),("mask",c.c_uint32),("receive",Complete),("context",c.c_void_p)]
    Subscribe=c.CFUNCTYPE(c.c_uint32,c.POINTER(Subscription),c.POINTER(c.c_uint64))
    class API4(c.Structure):
        _fields_=[("v3",API3),("subscribe",Subscribe),("unsubscribe",Unregister)]
    v4=c.cast(discover(4),c.POINTER(API4)).contents
    if v4.v3.v2.base.size!=c.sizeof(v4) or v4.v3.v2.base.version!=4 or v4.v3.capabilities & 15 != 15:
        raise ValueError("V4 events table layout and capabilities")
    sub=Subscription(c.sizeof(Subscription),7,cb,None)
    if v4.subscribe(c.byref(sub),c.byref(handle)) or not handle.value: raise ValueError("Subscribe")
    event_token=handle.value
    if v2.remove(event_token)!=5 or v4.unsubscribe(event_token) or v4.unsubscribe(event_token)!=5:
        raise ValueError("Subscription lifetime")
    sub.mask=8
    if v4.subscribe(c.byref(sub),c.byref(handle))!=1 or handle.value or calls:
        raise ValueError("Unknown event mask accepted")
    return {"abi":[1,2,3,4],"event_subscription_bytes":sub.size,"request_bytes":q.size,"action_bytes":action.size,"local_parts_and_explicit_fit":True,"actor_skin_invalidation":True,"preload_and_validation":"passed"}

if __name__=="__main__":
    import argparse
    import json
    from pathlib import Path
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("dll",type=Path)
    path=cli.parse_args().dll.resolve()
    kernel=c.WinDLL("kernel32",use_last_error=True)
    kernel.LoadLibraryExW.argtypes=[c.c_wchar_p,c.c_void_p,c.c_uint];kernel.LoadLibraryExW.restype=c.c_void_p
    kernel.GetProcAddress.argtypes=[c.c_void_p,c.c_char_p];kernel.GetProcAddress.restype=c.c_void_p
    kernel.FreeLibrary.argtypes=[c.c_void_p]
    handle=kernel.LoadLibraryExW(str(path),None,0x100|0x1000)
    if not handle:raise c.WinError(c.get_last_error())
    try:print(json.dumps(exercise_export(kernel,handle)))
    finally:kernel.FreeLibrary(handle)
