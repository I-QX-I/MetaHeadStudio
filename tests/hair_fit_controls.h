#pragma once

// Reuse the shipping fit, persistence and draw math against a real example head.
inline void checkHairFitControls(const std::vector<agy_m3::Vec3>& face, const std::string& packId) {
    using namespace metahead_fw;
    using agy_m3::Vec3;
    HairSurfaceCache cache;
    std::vector<std::shared_ptr<const CanonicalHairSurface>> roomFits;
    unsigned builds=0;
    for (int i=0;i<8;++i) {
        roomFits.push_back(cache.acquire(packId,[&](auto& value){++builds;check(value.build(face,face),"Build registered surface");}));
        check(roomFits.front()==roomFits.back(),"Room actors must share a donor/receiver surface");
    }
    const auto anchor=face[face.size()/2];
    check(builds==1 && agy_m3::Length(roomFits.front()->fit(anchor)-anchor)<1.e-6f,
          "Identical registered skin preserves the original root when optional eye surfaces are absent");
    std::weak_ptr<const CanonicalHairSurface> released=roomFits.front();
    roomFits.clear();
    check(released.expired(),"Unloading the room releases its fitted volume");
    auto shifted=face;
    for (auto& p:shifted) p.x+=.25f;
    const auto configure=[&](auto& s){check(s.build(face,shifted),"Create translated receiving face");};
    const auto full=cache.acquire(packId,configure);
    const auto revised=cache.acquire(packId,configure,true);
    check(full!=revised && agy_m3::Length(revised->fit(anchor)-(anchor+full->fit(anchor))*.5f)<1.e-5f,
          "Previously fitted and unknown grooms use separate cached fields and move their roots by the measured amount");
    HairRestCache streams;
    auto sharedA=streams.acquire(full,face), sharedB=streams.acquire(full,face);
    check(sharedA==sharedB && streams.acquire(revised,face)!=sharedA && streams.acquire(full,shifted)!=sharedA,
          "Fitted rest streams use the actual mesh contents and receiving field and share across actors");
    std::weak_ptr<const std::vector<Vec3>> unused=sharedA;
    sharedA.reset();sharedB.reset();
    check(unused.expired(),"Removing the last actor releases its fitted hair stream");
    check(ReadHairFaceAnchors(std::vector<std::uint8_t>(16),{}).empty(),"Truncated TRI offers no dense correspondences");
    CanonicalHairSurface invalid;
    auto broken=face;
    std::reverse(broken.begin(),broken.end());
    check(!invalid.build(face,broken),"A matching vertex count does not validate a scrambled correspondence");
    std::fill(broken.begin(),broken.end(),Vec3{});
    check(!invalid.build(face,broken) && !invalid.valid(),"Zero-volume receiver rejected");
    broken.front().x=std::numeric_limits<float>::max();
    check(!invalid.build(broken,face) && !invalid.valid(),"Overflowing donor rejected before grid allocation");
    ActorCustomizationState pose;
    pose.metaHeadEnabled = true;
    pose.packId = packId;
    pose.hairMode = 1;
    pose.hairFitYawDeg = 35.f;
    pose.hairFitRollDeg = -17.f;
    pose.hairRootContact[2]=-.25f;
    pose.hairRootContact[15]=.5f;
    ActorCustomizationState restored;
    std::string error;
    check(DeserializeActorStateFromJson(SerializeActorStateToJson(pose, ""), restored, error) &&
        restored.hairFitYawDeg == 35 && restored.hairFitRollDeg == -17 && restored.hairRootContact==pose.hairRootContact, "angles in appearance preset");
    check(DeserializeActorStateFromJson(R"({"hair_fit_pitch_deg":7})", restored, error) &&
        restored.hairFitYawDeg == 0 && restored.hairFitRollDeg == 0 && restored.hairRootContact[15]==0.f, "legacy preset over an edited actor");
    using Actors = std::unordered_map<std::uint32_t, ActorCustomizationState>;
    Actors actors{{20, pose}}, fromSave;
    const auto bytes = SerializeActorMapToCosaveBlob(actors);
    check(DeserializeActorMapFromCosaveBlob(bytes.data(), bytes.size(), fromSave, [](auto old, auto& id){
        id=old; return true;
    }) && fromSave.at(20).hairFitYawDeg == 35 && fromSave.at(20).hairFitRollDeg == -17 && fromSave.at(20).hairRootContact==pose.hairRootContact, "angles in co-save");
    rapidjson::Document brokenContact;
    brokenContact.Parse(R"({"hair_root_contact":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,9]})");
    check(!ReadHairRootContact(brokenContact,restored),"Reject invalid root contact");
    pose.ResetHairFit();
    check(pose.hairFitYawDeg == 0 && pose.hairFitRollDeg == 0 && pose.hairMode == 1 &&
        pose.hairSkullPushOut == 0.f && pose.hairRootContact[2]==0.f && pose.hairRootContact[15]==0.f, "neutral trial fit and preserve selection");
    const auto neutralHash=pose.ComputeGeometryHash();
    pose.hairFitYawDeg = 45;
    const Vec3 pivot{2, 3, 111};
    const auto transform = [&](Vec3 v){
        return TransformHairVertexInCanonicalSpace(v, pivot, 1, {}, pose, nullptr);
    };
    check(agy_m3::Length(transform(pivot)-pivot)<.0001f,"stationary pivot");
    check(agy_m3::Length(transform(pivot+Vec3{0,2,0})-(pivot+Vec3{1.414214f,1.414214f,0}))<.001f &&
        pose.ComputeGeometryHash()!=neutralHash,"yaw moves the entire crown");
    const auto yawHash=pose.ComputeGeometryHash();
    pose.hairFitYawDeg=0;
    pose.hairFitRollDeg=30;
    check(agy_m3::Length(transform(pivot+Vec3{0,0,2})-(pivot+Vec3{1,0,1.73205f}))<.001f &&
        pose.ComputeGeometryHash()!=yawHash && pose.ComputeGeometryHash()!=neutralHash,"side tilt");

    CranialAntiClipField skull;
    BuildCranialAntiClipField(face,skull);
    check(skull.valid,"real skull");
    auto source=face;
    const Vec3 sourceShift{-.4f,.75f,-2.2f};
    for(auto& v:source) v=v+sourceShift;
    std::vector<Vec3> cap, alreadySeated;
    for(int i=0;i<96;++i) {
        const float az=6.2831853f*(i+.33f)/96.f;
        for(int j=0;j<25;++j) {
            const float el=1.44f*(j+.47f)/25.f;
            const Vec3 dir{std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};
            alreadySeated.push_back(skull.center+dir*(skull.SampleRadius(dir)+std::clamp(.009f*skull.meanRadius,.045f,.095f)));
            const Vec3 d=dir*(skull.SampleRadius(dir)+.30f);
            cap.push_back(skull.center+Vec3{d.x*1.07f+1.0f,d.y*.94f-.65f,d.z+.85f}+sourceShift);
        }
    }
    cap.insert(cap.end(), 3000, skull.center+Vec3{0, 0, 41});
    ActorCustomizationState fitted;
    HairFitQuality q;
    check(SolveSmartExternalHairAutoFit(alreadySeated,face,fitted,nullptr,&q) &&
        fitted.hairSkullPushOut==0.f && fitted.hairFitOffsetY==0.f && fitted.hairFitOffsetZ==0.f,
        "well-seated hair retains every authored position without clearance");
    auto sculptedVolume=alreadySeated;
    for (auto& v:sculptedVolume) {
        const auto d=v-skull.center;
        const auto dir=d*(1.f/agy_m3::Length(d));
        if (dir.z>.82f || dir.y<-.3f) v=v+dir*1.6f;
    }
    check(SolveSmartExternalHairAutoFit(sculptedVolume,face,fitted,nullptr,&q) &&
        fitted.hairFitOffsetY==0.f && fitted.hairFitOffsetZ==0.f && fitted.hairSkullPushOut==0.f,
        "an intentionally full rear and crown cannot pull a seated hairline toward the scalp");
    // Both sides already have room. Seating the forehead must not drive the
    // whole rig rearward and open the back farther, including an old saved fit.
    auto looseFront=alreadySeated;
    for (auto& v:looseFront) {
        const auto d=v-skull.center;
        const auto dir=d*(1.f/agy_m3::Length(d));
        if (dir.y>.25f && dir.z<.67f) v=v+dir*(.12f*skull.meanRadius);
        if (dir.y<-.3f) v=v+dir*(.10f*skull.meanRadius);
    }
    fitted.ResetHairFit();
    check(SolveSmartExternalHairAutoFit(looseFront,face,fitted,nullptr,&q) && q.rearSectors>=3 &&
        fitted.hairFitOffsetY>=-.071f*skull.meanRadius && q.rearOpening<=.036f*skull.meanRadius &&
        q.frontHoverAfter+0.02f<q.frontHoverBefore,"forehead and rear mounting are balanced on a loose cap");
    const auto balanced=fitted.ComputeGeometryHash();
    fitted.hairFitOffsetY=-2.f; fitted.hairFitOffsetZ=1.6f;
    check(SolveSmartExternalHairAutoFit(looseFront,face,fitted,nullptr,&q) && fitted.ComputeGeometryHash()==balanced,
        "explicit rematch recovers an overly rearward saved placement without prior reset");
    auto shiftedBack=alreadySeated;
    for (auto& v:shiftedBack) v.y-=.7f;
    check(SolveSmartExternalHairAutoFit(shiftedBack,face,fitted,nullptr,&q) && fitted.hairFitOffsetY>.1f &&
        q.rearGapAfter<q.rearGapBefore,"a rig genuinely mounted too far aft can move forward");
    auto floating=alreadySeated;
    for (auto& v:floating) v=v+Vec3{0.f,.65f,.45f};
    check(SolveSmartExternalHairAutoFit(floating,face,fitted,nullptr,&q) && q.frontalSectors>=3 &&
        q.frontHoverAfter+.04f<q.frontHoverBefore && (fitted.hairFitOffsetY<-.1f || fitted.hairFitOffsetZ<-.1f) &&
        fitted.hairFitPitchDeg==0.f,"a known floating forehead seats using translation");
    fitted.ResetHairFit();
    check(SolveSmartExternalHairAutoFit(cap,face,fitted,&source,&q),"full cap with far-away ornament");
    std::cout << "hair_fit_cap sectors=" << q.measuredSectors << " error=" << q.errorBefore << "," << q.errorAfter
              << " penetration=" << q.insideBefore << "," << q.insideAfter << "," << q.insideAfterSurface
              << " hover=" << q.hoverBefore << "," << q.hoverAfter
              << " offset=" << fitted.hairFitOffsetX << "," << fitted.hairFitOffsetZ << "\n";
    check(q.measuredSectors>=36 && q.frontalSectors>=3 && q.frontHoverAfter<=q.frontHoverBefore+.02f &&
        q.insideAfterSurface<=q.insideBefore+.001f && fitted.hairFitOffsetX==0.f,
        "preserve a seated forehead on an asymmetric cut and resolve its penetrations");
    check(fitted.hairFitScale==1.f && fitted.hairFitScaleX==1.f && fitted.hairFitScaleY==1.f && fitted.hairFitScaleZ==1.f &&
        fitted.hairFitPitchDeg==0.f && fitted.hairSkullPushOut>0.f && q.insideAfterSurface<q.insideAfter,
        "contact correction relieves measured penetration while preserving mounting angles and scale");
    auto first=fitted;
    std::reverse(cap.begin(),cap.end());
    check(SolveSmartExternalHairAutoFit(cap,face,fitted,&source) &&
        fitted.ComputeGeometryHash()==first.ComputeGeometryHash(),"repeat fit from immutable rest vertices");
    fitted.hairFitPitchDeg=9.f; fitted.hairFitRollDeg=-6.f; fitted.hairFitOffsetX=.7f; fitted.hairFitScaleX=1.02f;
    check(SolveSmartExternalHairAutoFit(cap,face,fitted,&source) && fitted.hairFitPitchDeg==9.f &&
        fitted.hairFitRollDeg==-6.f && fitted.hairFitOffsetX==.7f && fitted.hairFitScaleX==1.02f,
        "automatic fitting preserves the player's parting, angles and width");
    fitted.hairFitYawDeg=13.f;
    auto hash=fitted.ComputeGeometryHash();
    check(!SolveSmartExternalHairAutoFit(std::vector<Vec3>(100,cap.back()),face,fitted,&source) &&
        fitted.ComputeGeometryHash()==hash,"an isolated lock cannot overwrite the manual pose");
    std::cout << "hair_fit axes_yaw_roll=PASS preset_save_migration=PASS repeat=PASS limited_coverage=PASS sectors="
        << q.measuredSectors << " error_before=" << q.errorBefore << " error_after=" << q.errorAfter
        << " penetration_before=" << q.insideBefore << " penetration_after=" << q.insideAfter << "\n";
}
