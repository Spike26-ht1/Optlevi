#include "../src/engine/shaderpack/ZipPack.h"
#include <iostream>
int main(int argc,char** argv){
    if(argc!=2)return 2;
    auto pack=optlevi::engine::shaderpack::inspectZip(argv[1]);
    std::cout<<"JSE original BSL catalog: "<<pack->inventory<<"\n";
    std::cout<<"JSE executable: "<<pack->executable()<<" / "<<pack->reason<<"\n";
    return pack->inventory.empty()||pack->executable()?1:0;
}
