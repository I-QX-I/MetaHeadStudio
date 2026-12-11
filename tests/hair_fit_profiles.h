// Exercise the actual files written by the game and the command identity passed between threads.
inline void checkHairFitProfiles() {
    using namespace metahead_fw;
    struct TempProfiles {
        fs::path root=fs::temp_directory_path() / ("mhs-fit-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        ~TempProfiles(){std::error_code ec;fs::remove_all(root,ec);}
    } files;
    check(fs::create_directory(files.root),"create isolated fit-profile directory");
    ActorCustomizationState a{};
    a.packId="diao-chan";a.metaHeadEnabled=true;a.hairMode=1;
    a.externalHairPlugin="Example Hair.esp";a.externalHairLocalFormID=37;a.externalHairEditorID="StyleA";
    a.ResetHairFit();
    a.hairFitYawDeg=-19;a.hairFitOffsetX=2;
    check(SaveHairFitProfile(files.root,a),"write first fit profile");
    auto b=a;b.packId="default-male";
    check(!LoadHairFitProfile(files.root,b),"other head cannot inherit first fit");
    b.hairFitYawDeg=8;check(SaveHairFitProfile(files.root,b),"write second head profile");
    auto c=a;c.externalHairPlugin="example hair.ESP";c.externalHairEditorID="Renamed";c.ResetHairFit();
    check(LoadHairFitProfile(files.root,c) && c.hairFitYawDeg==-19 && c.hairFitOffsetX==2,"stable plugin identity");
    b.ResetHairFit();check(LoadHairFitProfile(files.root,b) && b.hairFitYawDeg==8,"second head keeps independent fit");
    c=a;c.hairFitScale=std::numeric_limits<float>::quiet_NaN();
    check(!SaveHairFitProfile(files.root,c),"reject nonfinite fit");
    check(LoadHairFitProfile(files.root,c) && c.hairFitYawDeg==-19,"failed write preserves last good fit");
    c.hairFitRollDeg=11;check(SaveHairFitProfile(files.root,c) && LoadHairFitProfile(files.root,a) && a.hairFitRollDeg==11,"replace fit");
    auto modular=a;modular.hairMode=0;modular.selectedModularHairKey="diao-chan:default";
    check(!LoadHairFitProfile(files.root,modular) && SaveHairFitProfile(files.root,modular),"modular fit independent of external");
    const auto dest=HairFitProfilePath(files.root,b);
    fs::copy_file(HairFitProfilePath(files.root,a),dest,fs::copy_options::overwrite_existing);
    check(!LoadHairFitProfile(files.root,b) && b.hairFitYawDeg==8,"reject mismatched embedded pair");
    std::ofstream(dest,std::ios::trunc)<<"{}";
    check(!LoadHairFitProfile(files.root,b) && b.hairFitYawDeg==8,"reject incomplete file without partial updates");
    const auto legacy=files.root/MakeExternalHairFitPresetFilename(b.externalHairPlugin,b.externalHairLocalFormID,b.externalHairEditorID);
    auto writeLegacy=[&](unsigned id){
        std::ofstream out(legacy);
        out<<R"({"schema":"metahead-hair-fit/1","plugin":"Example Hair.esp","local_form_id":)"<<id;
        for (const auto& field:kFitParameters) {
            if (field.member==&ActorCustomizationState::hairFitYawDeg || field.member==&ActorCustomizationState::hairFitRollDeg) continue;
            out<<",\""<<field.key<<"\":"<<a.*field.member;
        }
        out<<"}";
    };
    writeLegacy(38);check(!LoadHairFitProfile(files.root,b,true),"legacy identity mismatch");
    writeLegacy(37);check(!LoadHairFitProfile(files.root,b),"no implicit legacy fallback");
    check(LoadHairFitProfile(files.root,b,true) && b.hairFitYawDeg==0 && b.hairFitRollDeg==0 && b.hairFitOffsetX==2,"explicit legacy import");
    const HairFitRequest req{HairFitCommand::save,20,5,77,a.packId,HairFitStyleKey(a)};
    check(req.Matches(20,5,77,a) && !req.Matches(21,5,77,a) && !req.Matches(20,6,77,a) &&
          !req.Matches(20,5,78,a) && !req.Matches(20,5,77,b) && !req.Matches(20,5,77,modular),"fit command remains on selected actor/session/head/style");
    a.metaHeadEnabled=false;check(!req.Matches(20,5,77,a),"restored actor ignores stale fit");
    a.packId="../invalid";check(!SaveHairFitProfile(files.root,a),"invalid pack ID");
}
