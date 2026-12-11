#include <stdio.h>
#include "../examples/sdk/list_heads.c"
int cpp_client_probe(HMODULE dll);

static void unexpected(const MHS_Result* result,void* user) {
    (void)result;
    *(int*)user=1;
}

int wmain(int argc,wchar_t** argv) {
    int calls=0;
    if (argc!=2) return 2;
    HMODULE dll=LoadLibraryExW(argv[1],NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) return 3;
    const uint32_t legacy=list_first_metahead();
    const uint32_t pick=try_local_part(20,MHS_HAIR,"Skyrim.esm",1951,unexpected,&calls);
    const uint32_t reset=try_local_part(20,MHS_BROW,"",0,unexpected,&calls);
    const uint32_t wrong=try_local_part(20,MHS_LASH,"Skyrim.esm",21,unexpected,&calls);
    const uint32_t explicit_match=match_selected_hair(20,unexpected,&calls);
    const int v2=cpp_client_probe(dll);
    FreeLibrary(dll);
    if (legacy!=MHS_NOT_READY || pick!=MHS_NOT_READY || reset!=MHS_NOT_READY ||
        wrong!=MHS_BAD_ARGUMENT || explicit_match!=MHS_NOT_READY || calls || !v2) return 1;
    puts("public C/C++ clients loaded supplied DLL: V1 query, V2 register/unregister, V3 select/reset/explicit match and reject: PASS");
    return 0;
}
