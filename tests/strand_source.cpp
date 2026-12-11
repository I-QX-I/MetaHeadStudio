// Read this authoring fixture as standard Alembic ICurves without host-application resampling.
#include <Alembic/AbcGeom/All.h>
#include <Alembic/AbcCoreOgawa/All.h>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
using namespace Alembic::AbcGeom;
int main() {
    try {
        Alembic::Abc::IArchive abc(Alembic::AbcCoreOgawa::ReadArchive(),"groom.abc");
        for(auto name:{"Strands","Guides"}) {
            ICurves curves(abc.getTop(),name);
            auto& schema=curves.getSchema();
            auto sample=schema.getValue();
            auto positions=sample.getPositions();
            auto counts=sample.getCurvesNumVertices();
            auto widths=schema.getWidthsParam().getExpandedValue().getVals();
            if(counts->size()==0 || widths->size()!=positions->size()) return 2;
            std::ofstream out(std::string(name)+".src",std::ios::binary);
            uint32_t count=static_cast<uint32_t>(counts->size()), total=static_cast<uint32_t>(positions->size());
            out.write(reinterpret_cast<char*>(&count),4);out.write(reinterpret_cast<char*>(&total),4);
            out.write(reinterpret_cast<const char*>(counts->get()),count*4);
            out.write(reinterpret_cast<const char*>(positions->get()),total*12);
            out.write(reinterpret_cast<const char*>(widths->get()),total*4);
            if(!out.good()) return 3;
        }
    } catch(const std::exception& e) {std::cerr<<e.what();return 1;}
    return 0;
}
