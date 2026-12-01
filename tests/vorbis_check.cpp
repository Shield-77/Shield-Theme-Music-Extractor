#include "../include/shield_vorbis_check.h"
#include "../include/shield_ogg_check.h"
#include <cassert>
#include <iostream>
#include <unistd.h>
static void check(const char *path,uint64_t expected,bool valid) {
    FILE *f=fopen(path,"rb"); assert(f);
    unsigned char buffer[8192]; size_t n; uint64_t bytes=0;
    uLong crc=crc32(0L,Z_NULL,0);
    while((n=fread(buffer,1,sizeof(buffer),f))>0) { crc=crc32(crc,buffer,(uInt)n); bytes+=n; }
    assert(!ferror(f)); rewind(f);
    assert(shieldogg::validate(f,bytes,crc,[](){return false;},[](uint64_t,uint64_t){}));
    rewind(f);
    uint64_t got=0,total=0;
    bool ok=shieldvorbis::validate(f,[](){return false;},[&](uint64_t n,uint64_t t){got=n;total=t;});
    std::cerr<<path<<": valid="<<ok<<" expected-valid="<<valid<<" decoded="<<got<<" total="<<total<<" expected-frames="<<expected<<std::endl;
    assert(ok==valid);
    if(valid) { assert(got==expected && total==expected); std::cout<<path<<": "<<got<<" PCM frames PASS\n"; }
    else std::cout<<path<<": rejected incompatible chained stream PASS\n";
}
int main(int argc,char **argv) {
    assert(argc==2); assert(chdir(argv[1])==0);
    check("mono.ogg",12345,true);
    check("stereo.ogg",22222,true);
    check("short.ogg",17,true);
    check("chain.ogg",34567,true);
    check("mixed-rate.ogg",0,false);
    check("mixed-channels.ogg",0,false);
    FILE *f=fopen("mono.ogg","rb"); assert(f);
    assert(!shieldvorbis::validate(f,[](){return true;},[](uint64_t,uint64_t){}));
    std::cout<<"Vorbis validation and cancellation: 7 cases PASS\n";
}
