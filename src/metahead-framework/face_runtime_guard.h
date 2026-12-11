#pragma once
#include <windows.h>
#include <cstdint>
#include <limits>

namespace metahead::startup {
// Inspect only the previously selected game callback. Unknown layouts stay
// unavailable; this guard does not locate replacements or follow jump stubs.
inline bool readableGameFaceCode(std::uintptr_t begin,std::size_t length) {
    if (!begin || !length || length>std::numeric_limits<std::uintptr_t>::max()-begin) return false;
    const auto end=begin+length;
    const auto image=GetModuleHandleW(nullptr);
    while (begin<end) {
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQuery(reinterpret_cast<const void*>(begin),&page,sizeof(page))!=sizeof(page) ||
            page.State!=MEM_COMMIT || page.Type!=MEM_IMAGE || page.AllocationBase!=image ||
            (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
            !(page.Protect&(PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) return false;
        const auto base=reinterpret_cast<std::uintptr_t>(page.BaseAddress);
        if (base>begin || page.RegionSize>std::numeric_limits<std::uintptr_t>::max()-base) return false;
        const auto next=base+page.RegionSize;
        if (next<=begin) return false;
        begin=next;
    }
    return true;
}

inline bool usableSkinDispatch(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION page{};
    if (!address || VirtualQuery(reinterpret_cast<const void*>(address),&page,sizeof(page))!=sizeof(page) ||
        page.State!=MEM_COMMIT || (page.Protect&(PAGE_GUARD|PAGE_NOACCESS)) ||
        !(page.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY))) return false;
    if (page.Type==MEM_IMAGE) {
        HMODULE owner{};
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address),&owner) && owner==page.AllocationBase;
    }
    // FSMP installs a branch relay for its existing single-geometry dispatch.
    return page.Type==MEM_PRIVATE && GetModuleHandleW(L"hdtSMP64.dll")!=nullptr;
}

// Only the game and the supported skin-physics provider own implementations
// of this contract. A different loaded module can contain executable pages
// without implementing the required single-geometry callback.
inline bool knownSkinOwner(std::uintptr_t address,bool& game) {
    game=false;
    if (!usableSkinDispatch(address)) return false;
    MEMORY_BASIC_INFORMATION page{};
    if (VirtualQuery(reinterpret_cast<const void*>(address),&page,sizeof(page))!=sizeof(page)) return false;
    game=page.Type==MEM_IMAGE && page.AllocationBase==GetModuleHandleW(nullptr);
    if (game) return true;
    const auto fsmp=GetModuleHandleW(L"hdtSMP64.dll");
    return fsmp && (page.Type==MEM_PRIVATE || page.AllocationBase==fsmp);
}
}

