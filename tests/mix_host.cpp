#include "retrogo/module.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <vector>
#include <cstring>
#include <algorithm>
extern "C" RgResult rg_open(const RgHost*,uint32_t);
extern "C" RgResult rg_run(uint32_t,const uint16_t**,RgAudioFrame*);
static std::vector<unsigned char> data;
static int read(void*,uint32_t off,void* dest,uint32_t bytes){
    if(off>data.size() || bytes>data.size()-off) return 1;
    memcpy(dest,data.data()+off,bytes);
    return 0;
}
int main(int argc,char** argv){
    assert(argc==4);
    std::ifstream album(argv[1],std::ios::binary), module(argv[2],std::ios::binary);
    RgCoreHeader header{};
    module.read((char*)&header,sizeof header);
    module.seekg(0,std::ios::end);
    assert(retrogo::validate(header,module.tellg())==retrogo::ModuleStatus::Ok);
    assert(retrogo::supports(header,"mix") && header.abi==4);
    data.assign(std::istreambuf_iterator<char>(album),{});
    RgHost host{nullptr,read};
    assert(rg_open(&host,data.size()-512)==RG_BAD_ROM);
    assert(rg_open(&host,data.size())==RG_OK);
    const uint16_t *img=nullptr;
    int16_t samples[256];
    RgAudioFrame audio{samples,256,0};
    auto play=[&](uint32_t key=0u){
        assert(rg_run(key,&img,&audio)==RG_OK && img && audio.frames==256);
    };
    assert(rg_run(0,&img,nullptr)==RG_OK);
    const unsigned count=data.size()/512-1;
    for (unsigned i=0;i<count+1;++i){
        play();
        assert(!memcmp(samples,data.data()+512*(1+i%count),512));
        if(i==7111) {
            std::ofstream picture(argv[3],std::ios::binary);
            picture.write((const char*)img,320*240*2);
        }
    }
    play(1<<RG_A);
    assert(std::all_of(samples,samples+256,[](auto x){return x==0;}));
    play(); play(1<<RG_A);
    assert(!memcmp(samples,data.data()+1024,512));
    play(1<<RG_RIGHT);
    uint32_t first;
    memcpy(&first,data.data()+80,4);
    assert(!memcmp(samples,data.data()+(first+1)*512,512));
    play(1<<RG_LEFT); play(1<<RG_START);
    assert(memcmp(samples,data.data()+1024,512));
    play();play(1<<RG_START);play(1<<RG_UP);play(1<<RG_DOWN);
    play(1<<RG_SELECT);
    assert(!memcmp(samples,data.data()+512,512));
    play(1<<RG_B);
    for(unsigned i=2;i<=first;i++) play();
    assert(!memcmp(samples,data.data()+512,512));
    printf("PASS %u blocks, full album, wrap, pause, skip, bandwidth, repeat, validation.\n",count);
}
