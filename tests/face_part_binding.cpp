// Run against a read-only SkyrimSE.exe 1.5.97 to verify the live adapter's resolver.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include "../src/metahead-framework/reference_scene.h"

void require(bool value,const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

int wmain(int argc,wchar_t** argv) try {
    require(argc==2,"expected SkyrimSE.exe 1.5.97 path");
    std::ifstream file(std::filesystem::path(argv[1]),std::ios::binary|std::ios::ate);
    require(file && file.tellg()>0,"cannot read executable");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.tellg()));
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char*>(bytes.data()),bytes.size())),"short read");
    auto at=[&]<class T>(std::size_t offset) {
        require(offset<=bytes.size() && sizeof(T)<=bytes.size()-offset,"truncated PE structure");
        T result{};
        std::memcpy(&result,bytes.data()+offset,sizeof(T));
        return result;
    };
    const auto dos=at.operator()<IMAGE_DOS_HEADER>(0);
    require(dos.e_magic==IMAGE_DOS_SIGNATURE && dos.e_lfanew>=0,"invalid DOS header");
    const auto nt=at.operator()<IMAGE_NT_HEADERS64>(dos.e_lfanew);
    require(nt.Signature==IMAGE_NT_SIGNATURE && nt.FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64,"expected x64 executable");
    const auto sectionTable=dos.e_lfanew+offsetof(IMAGE_NT_HEADERS64,OptionalHeader)+nt.FileHeader.SizeOfOptionalHeader;
    auto data=[&](DWORD rva,std::size_t size) {
        for (unsigned i=0;i<nt.FileHeader.NumberOfSections;i++) {
            const auto s=at.operator()<IMAGE_SECTION_HEADER>(sectionTable+i*sizeof(IMAGE_SECTION_HEADER));
            if (rva<s.VirtualAddress) continue;
            const auto displacement=rva-s.VirtualAddress;
            const auto start=std::size_t(s.PointerToRawData)+displacement;
            if (displacement<s.SizeOfRawData && size<=s.SizeOfRawData-displacement &&
                start<=bytes.size() && size<=bytes.size()-start) return bytes.data()+start;
        }
        throw std::runtime_error("RVA outside image sections");
    };
    const auto unwind=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    const auto* entries=data(unwind.VirtualAddress,unwind.Size);
    auto entryAt=[&](std::uintptr_t rva) {
        for (std::size_t i=0; i+sizeof(RUNTIME_FUNCTION)<=unwind.Size; i+=sizeof(RUNTIME_FUNCTION)) {
            RUNTIME_FUNCTION range{};
            std::memcpy(&range,entries+i,sizeof(range));
            if (range.BeginAddress<=rva && rva<range.EndAddress) return range;
        }
        return RUNTIME_FUNCTION{};
    };

    constexpr DWORD attach=0x3DC1C0, skinSite=attach+0x108, manager=0x1EBEB40, shader=0x3D2A60;
    constexpr DWORD expectedBuild=0x3D2600, expectedSkin=0x3D8840;
    const auto start=entryAt(attach), tail=entryAt(skinSite);
    require(start.BeginAddress==attach && tail.EndAddress>=skinSite+5,"attach/skin unwind identity");
    const auto valid=[&](std::uintptr_t target){return target && entryAt(target).BeginAddress==target;};
    const auto* code=data(attach,skinSite+5-attach);
    const auto build=metahead::facePartConstructor(attach,code,skinSite-attach,manager,shader,valid);
    const auto* call=data(skinSite,5);
    require(build==expectedBuild && call[0]==0xE8 &&
        metahead::relativeTarget(skinSite+5,call+1)==expectedSkin,"unrecognized part dispatch");
    require(!metahead::facePartConstructor(attach,code,skinSite-attach,manager+8,shader,valid),"accepted foreign singleton");
    require(!metahead::facePartConstructor(attach,code,skinSite-attach,manager,shader+4,valid),"accepted foreign shader");
    require(!metahead::facePartConstructor(attach,code,skinSite-attach,manager,shader,[](auto){return false;}),"accepted non-entry");
    struct Part { int type; std::vector<Part*> extraParts; };
    Part oral{0},eyeShell{0},face{1,{&oral}},eyes{2,{&eyeShell}},lash{0};
    eyeShell.extraParts={&oral,&eyes}; // shared and cyclic HNAM targets cannot re-emit a slot
    std::vector<Part*> order;
    for (auto* root:{&face,&eyes,&lash}) metahead::collectFaceParts(root,order);
    require(order==std::vector<Part*>{&face,&oral,&eyes,&eyeShell,&lash},"standalone Misc or HNAM loss");
    using Mat=metahead::FacePartMaterial;
    using Palette=metahead::FacePalette;
    require(metahead::classifyFacePalette(8,true,false)==Palette::native,"vanilla external skin changed");
    for (auto count:{10u,29u,39u,42u,64u}) {
        require(metahead::classifyFacePalette(count,true,true)==Palette::extendedHair,"registered FSMP palette blocked");
        require(metahead::classifyFacePalette(count,true,false)==Palette::missingProvider,"unbound extended palette admitted");
        require(metahead::classifyFacePalette(count,false,true)==Palette::invalidPack,"invalid authored pack accepted");
    }
    using metahead::isFacePartGeometry;
    require(isFacePartGeometry("MaleMouth",true,false,true,Mat::other),"HDPT mouth retained");
    require(isFacePartGeometry("OverhaulPart",false,true,true,Mat::other),"FMD or base-morph carrier retained");
    require(isFacePartGeometry("CustomBakedShape",false,false,true,Mat::face),"baked NPC skin retained");
    require(isFacePartGeometry("Eyes",false,false,true,Mat::eye),"baked eye retained");
    require(isFacePartGeometry("HairLine01",false,false,true,Mat::hair),"baked hair retained");
    for (auto layer : {"Face [Ovl0]", "Face [SOvl0]"}) {
        require(!isFacePartGeometry(layer,false,false,true,Mat::skinTint),
                "RaceMenu layer detached before its tint and texture were harvested");
    }
    require(isFacePartGeometry("FemaleHead",false,false,true,Mat::skinTint),
            "Authored skin-tinted head no longer participates in head replacement");
    require(!isFacePartGeometry("CameraMarker",false,false,false,Mat::face),"unskinned prop removed");
    require(!isFacePartGeometry("LightBeam",false,false,false,Mat::other),"effect removed");
    require(!isFacePartGeometry("Circlet",false,false,true,Mat::skinTint),"skinned accessory removed");
    require(!isFacePartGeometry("EarringFeather",false,false,true,Mat::hair),"hair-shader accessory removed");
    std::cout << "{\"guard_passed\":true,\"attach_rva\":\"0x" << std::hex << attach
        << "\",\"first_unwind_end\":\"0x" << start.EndAddress
        << "\",\"skin_unwind_end\":\"0x" << tail.EndAddress
        << "\",\"constructor_rva\":\"0x" << build << "\",\"manager_slot_rva\":\"0x" << manager
        << "\",\"prepare_shaders_rva\":\"0x" << shader << "\",\"skin_site_rva\":\"0x" << skinSite
        << "\",\"skin_target_rva\":\"0x" << expectedSkin
        << "\",\"negative_guards\":3,\"standalone_misc_and_cyclic_hnam\":true,\"head_part_and_accessory_cases\":12}\n";
    return 0;
} catch(const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
