// Included inside agy_m3 after Vec3 and the pack bounds are defined.
struct LowerNeckSurface {
    struct Tap { unsigned id; float weight; };
    struct Row { unsigned id; float fade,posterior; std::vector<Tap> taps; };
    // Sample a meridian over the whole neck root. A one-ring filter alone
    // cannot see a hollow spread across multiple otherwise smooth mesh rings.
    static constexpr int sectors=32, levels=9;
    struct Sample {std::array<Tap,3> taps{};};
    using Meridian=std::array<Sample,levels>;
    struct Location {unsigned id; int sector,level; float arc,height,side,posterior;};
    std::array<Meridian,sectors> grid{};
    std::vector<Location> locations;
    std::vector<Row> rows;
    std::array<int,1026> first{};
    std::array<float,1000> interiorBlend{};
    std::vector<std::pair<unsigned,unsigned>> copies;
    std::vector<std::pair<unsigned,unsigned>> scalpCopies;
    float scale{};

    void build(const std::vector<Vec3>& points,const std::vector<std::int16_t>& classes,
               const std::vector<std::uint16_t>& triangles,const std::vector<std::uint16_t>& scalp) {
        rows.clear(); copies.clear(); scalpCopies.clear(); locations.clear(); grid={}; first.fill(-1); interiorBlend.fill(0); scale=0;
        if (classes.size()!=points.size() || triangles.empty() || triangles.size()%3) return;
        for (unsigned i=0;i<classes.size();++i) {
            const int c=classes[i];
            if (c>=0 && c<1026 && first[c]<0) first[c]=static_cast<int>(i);
        }
        Vec3 center{};
        for (int i=1000;i<1026;++i) {
            if (first[i]<0) return;
            center+=points[first[i]]*(1.f/26);
        }
        std::array<float,1026> angle{},radius{};
        for (int i=0;i<1026;++i) if (first[i]>=0) {
            const auto p=points[first[i]]-center;
            angle[i]=std::atan2(p.x,p.y); radius[i]=std::hypot(p.x,p.y);
            if (i>=1000) scale+=radius[i]/26;
        }
        if (scale<1e-4f) return;
        std::vector<std::vector<unsigned>> neighbors(1000);
        for (size_t t=0;t<triangles.size();t+=3) {
            const auto a=triangles[t], b=triangles[t+1], c=triangles[t+2];
            if (std::max({a,b,c})>=classes.size()) return;
            const int ids[]={classes[a],classes[b],classes[c]};
            if (std::min({ids[0],ids[1],ids[2]})<0 || std::max({ids[0],ids[1],ids[2]})>=1026) continue;
            for (const int i:ids) if (i<1000) for (const int j:ids)
                if (i!=j) neighbors[i].push_back(j);
        }
        constexpr float turn=2*std::numbers::pi_v<float>;
        std::array<bool,1000> changed{};
        // Keep each UV copy of a physical vertex on the same meridian.
        // The plane crosses actual authored triangles, so denser or irregular
        // triangulation does not give one anatomical site a greater weight.
        std::array<float,sectors> floors{};
        for (int s=0;s<sectors;++s) {
            const float a=s*turn/sectors;
            float left=turn,right=turn; unsigned lo=1000,hi=1000;
            for (unsigned j=1000;j<1026;++j) {
                const float d=std::fmod(angle[j]-a+2*turn,turn);
                if (d<right) {right=d;hi=j;}
                if (turn-d<left) {left=turn-d;lo=j;}
            }
            const float frac=left/(left+right);
            grid[s][0].taps={Tap{lo,1-frac},Tap{hi,frac},Tap{}};
            const float z0=std::lerp(points[first[lo]].z,points[first[hi]].z,frac);
            floors[s]=z0;
            const Vec3 along{std::sin(a),std::cos(a),0}, across{along.y,-along.x,0};
            for (size_t t=0;t<triangles.size();t+=3) {
                const auto* tri=&triangles[t];
                const int c0=classes[tri[0]],c1=classes[tri[1]],c2=classes[tri[2]];
                if (std::min({c0,c1,c2})<0 || std::max({c0,c1,c2})>=1026) continue;
                const Vec3 p=points[tri[0]], d1=points[tri[1]]-p,d2=points[tri[2]]-p;
                const float x=Dot(center-p,across),x1=Dot(d1,across),x2=Dot(d2,across);
                if (std::min({0.f,x1,x2})>x || std::max({0.f,x1,x2})<x) continue;
                const float det=x1*d2.z-x2*d1.z;
                if (std::abs(det)<1e-7f) continue;
                for (int k=1;k<levels;++k) {
                    const float dz=z0+scale*(1.20f*k/(levels-1))-p.z;
                    const float u=(x*d2.z-x2*dz)/det,v=(x1*dz-x*d1.z)/det;
                    if (u<0 || v<0 || u+v>1 || Dot(p+d1*u+d2*v-center,along)<=0) continue;
                    grid[s][k].taps={Tap{unsigned(classes[tri[0]]),1.f-u-v},Tap{unsigned(classes[tri[1]]),u},Tap{unsigned(classes[tri[2]]),v}};
                }
            }
        }
        for (unsigned i=0;i<neighbors.size();++i) {
            auto& adj=neighbors[i];
            std::sort(adj.begin(),adj.end());
            adj.erase(std::unique(adj.begin(),adj.end()),adj.end());
            if (adj.size()<3 || adj.size()>32) continue;
            float left=turn,right=turn,zl=0,zr=0;
            for (int j=1000;j<1026;++j) {
                float a=std::fmod(angle[j]-angle[i]+turn,turn);
                if (a<right) {right=a; zr=points[first[j]].z;}
                if (turn-a<left) {left=turn-a; zl=points[first[j]].z;}
            }
            const float z=points[first[i]].z;
            const float sector=(angle[i]<0 ? angle[i]+turn : angle[i])*sectors/turn;
            const int si=std::min(int(sector),sectors-1);
            const float arc=sector-si;
            const float band=(z-std::lerp(floors[si],floors[(si+1)%sectors],arc))*(levels-1)/(1.20f*scale);
            if (band>0 && band<levels-1) {
                const float side=std::abs(std::sin(angle[i]));
                // The anterior flank carries both heads of the sternocleidomastoid.
                // Keep narrow tendon relief when smoothing the surrounding side wall.
                constexpr float degree=std::numbers::pi_v<float>/180;
                const float back=std::clamp((std::abs(angle[i])-85*degree)/(15*degree),0.f,1.f);
                const float relief=back*back*(3-2*back);
                // Retain the anterior tendon insertions and posterior midline.
                locations.push_back({i,si,int(band),arc,band-int(band),side*side*side*side,relief});
                changed[i]=true;
            }
            const float h=(z-(zl*right+zr*left)/(left+right))/scale;
            const float blend=std::clamp((h-.16f)/.20f,0.f,1.f);
            interiorBlend[i]=blend*blend*(3.f-2.f*blend);
            if (h<=0 || h>=.75f) continue;
            // Fit radius versus arc length and height. The weights reproduce a
            // plane even with uneven rings; reject extrapolation at open edges.
            struct Sample {unsigned id; double x,y,w;};
            std::vector<Sample> samples;
            double total=0,mx=0,my=0;
            for (auto j:adj) {
                const double x=std::remainder(angle[j]-angle[i],turn)*radius[i];
                const double y=points[first[j]].z-z;
                const double w=1/std::max(x*x+y*y,1e-8);
                samples.push_back({j,x,y,w}); total+=w; mx+=w*x; my+=w*y;
            }
            mx/=total; my/=total;
            double xx=0,xy=0,yy=0;
            for (auto [j,x,y,w]:samples) {
                x-=mx; y-=my; xx+=w*x*x; xy+=w*x*y; yy+=w*y*y;
            }
            const double det=xx*yy-xy*xy;
            if (det<=1e-8*std::max(1.,xx*yy)) continue;
            const double ax=(yy*mx-xy*my)/det, ay=(xx*my-xy*mx)/det;
            constexpr float degree=std::numbers::pi_v<float>/180;
            const float flank=std::clamp((std::abs(angle[i])-75*degree)/(20*degree),0.f,1.f);
            Row row{i,std::clamp((.75f-h)/.27f,0.f,1.f),flank*flank*(3-2*flank),{}};
            for (auto [j,x,y,w]:samples) {
                const double weight=w*(1/total-ax*(x-mx)-ay*(y-my));
                if (weight<-.001) {row.taps.clear();break;}
                row.taps.push_back({j,static_cast<float>(weight)});
            }
            if (!row.taps.empty()) {changed[i]=true; rows.push_back(std::move(row));}
        }
        for (unsigned i=0;i<classes.size();++i)
            if (classes[i]>=0 && classes[i]<1000 && changed[classes[i]]) copies.emplace_back(i,classes[i]);
        for (unsigned i=0;i<scalp.size();++i)
            if (scalp[i]<classes.size() && classes[scalp[i]]>=0 && classes[scalp[i]]<1000 && changed[classes[scalp[i]]])
                scalpCopies.emplace_back(i,classes[scalp[i]]);
    }

    void apply(std::vector<std::vector<Vec3>>& parts) const {
        if (rows.empty()) return;
        auto& head=parts.front();
        Vec3 center{};
        for (int i=1000;i<1026;++i) center+=head[first[i]]*(1.f/26);
        std::array<float,1026> original{},radius;
        for (unsigned i=0;i<first.size();++i) if (first[i]>=0) {
            const auto p=head[first[i]]-center;
            original[i]=std::hypot(p.x,p.y);
        }
        radius=original;
        const auto relax=[&](auto& field,float gain,float deadBand,float limit,bool posteriorOnly) {
            auto next=field;
            for (const auto& row:rows) {
                float average=0;
                for (auto tap:row.taps) average+=tap.weight*field[tap.id];
                const float residual=average-field[row.id];
                const float excess=std::max(0.f,std::abs(residual)-deadBand*scale);
                const float weight=gain*row.fade*(posteriorOnly ? row.posterior : 1.f);
                next[row.id]+=weight*std::copysign(std::min(excess,limit*scale),residual);
            }
            field=next;
        };
        for (int pass=0;pass<4;++pass) relax(radius,.55f,.004f,.035f,false);
        const auto localSurface=radius;
        auto collarSupport=radius;
        std::array<std::array<float,levels>,sectors> correction{}, supportCorrection{};
        for (int s=0;s<sectors;++s) {
            std::array<float,levels> curve{}, height{};
            bool complete=true, increasing=true;
            for (int k=0;k<levels;++k) {
                for (auto tap:grid[s][k].taps) if (tap.weight != 0.f) {
                    curve[k]+=tap.weight*radius[tap.id];
                    height[k]+=tap.weight*(head[first[tap.id]].z-center.z);
                }
                if (curve[k]<1e-4f) {complete=false;break;}
                if (k && height[k]-height[k-1]<1.e-4f*scale) increasing=false;
            }
            if (!complete) continue;
            // Quadratic continuation of the upper neck slope to the exact rim.
            // Fade at its upper anchor and bound the relief change by receiver scale.
            // The receiver weld changes both height and spacing between neck rings.
            // Continue the tangent in fitted coordinates; retain the endpoint range
            // of the original upper-slope estimate on a uniformly spaced neck.
            const float span=height.back()-height.front();
            const float supportSlope=std::clamp((curve.back()-curve[levels-3])*.5f,-.04f*scale,.04f*scale)*(levels-1);
            const float slope=increasing ? std::clamp((curve.back()-curve[levels-3])*span/(height.back()-height[levels-3]),
                                         -.04f*scale*(levels-1),.04f*scale*(levels-1)) : supportSlope;
            for (int k=1;k<levels-1;++k) {
                const float uniform=1.f-float(k)/(levels-1);
                const float support=curve.back()-supportSlope*uniform+(curve.front()-curve.back()+supportSlope)*uniform*uniform;
                supportCorrection[s][k]=.88f*std::min(1.f,4*uniform)*std::clamp(support-curve[k],-.12f*scale,.12f*scale);
                const float t=increasing ? (height.back()-height[k])/span : uniform;
                const float target=curve.back()-slope*t+(curve.front()-curve.back()+slope)*t*t;
                const float fade=std::min(1.f,4*t);
                correction[s][k]=.88f*fade*std::clamp(target-curve[k],-.12f*scale,.12f*scale);
            }
        }
        const auto collarTransition=[](const Location& loc) {
            const float t=std::clamp((loc.level+loc.height-1.5f)/2.f,0.f,1.f);
            return t*t*(3.f-2.f*t);
        };
        for (const auto& loc:locations) {
            const auto at=[&](int s){return std::lerp(correction[s][loc.level],correction[s][loc.level+1],loc.height);};
            // Use the broad circumference trend under a tendon; retain its
            // authored narrow relief. The two neighbouring sections prevent a
            // single groove or ridge from setting its own compensation.
            const auto broad=[&](int s) {
                return .25f*(at((s+sectors-1)%sectors)+2.f*at(s)+at((s+1)%sectors));
            };
            const int next=(loc.sector+1)%sectors;
            const auto support=[&](int s){return std::lerp(supportCorrection[s][loc.level],supportCorrection[s][loc.level+1],loc.height);};
            collarSupport[loc.id]+=loc.posterior*loc.side*std::lerp(support(loc.sector),support(next),loc.arc);
            const float old=loc.posterior*std::lerp(at(loc.sector),at(next),loc.arc);
            const float wide=std::lerp(broad(loc.sector),broad(next),loc.arc);
            radius[loc.id]+=loc.side*std::lerp(old,wide,collarTransition(loc));
        }
        // Relax adjacent rear rings after the silhouette change. At the edge of
        // the muscle belly ease back toward the locally fitted surface.
        for (int pass=0;pass<3;++pass) {
            relax(collarSupport,.60f,.001f,.025f,true);
            relax(radius,.60f,.001f,.025f,true);
        }
        for (const auto& loc:locations)
            collarSupport[loc.id]=std::lerp(localSurface[loc.id],collarSupport[loc.id],(1.f+2.f*loc.posterior)/3.f);
        for (const auto& loc:locations)
            radius[loc.id]=std::lerp(localSurface[loc.id],radius[loc.id],
                std::lerp((1.f+2.f*loc.posterior)/3.f,.72f+.28f*loc.posterior,collarTransition(loc)));
        // The blend between neighbouring sections can introduce a new local
        // ridge. Fair only residuals above the dead band on the measured surface.
        // The rim and jaw never appear in the writable neighbourhood rows.
        for (int pass=0;pass<3;++pass) relax(radius,.55f,.0015f,.012f,false);
        std::array<Vec3,1000> delta{};
        for (int id=0;id<1000;++id) if (original[id]>1e-4f) {
            const auto p=head[first[id]]-center;
            // Preserve the support of the exact receiving rim and ease the
            // interior correction in continuously across the neighbouring rows.
            const float fitted=std::lerp(collarSupport[id],radius[id],interiorBlend[id]);
            delta[id]=Vec3{p.x,p.y,0}*((fitted-original[id])/original[id]);
        }
        for (auto [index,id]:copies) head[index]+=delta[id];
        if (parts.size()>8) for (auto [index,id]:scalpCopies)
            if (index<parts[8].size()) parts[8][index]+=delta[id];
    }
};
