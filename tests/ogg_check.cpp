#include "../include/shield_ogg_check.h"
#include <cassert>
#include <iostream>
#include <vector>
#include <cstring>
static std::vector<unsigned char> generate(int serial,bool eos=true) {
    ogg_stream_state os; assert(ogg_stream_init(&os,serial)==0);
    std::vector<unsigned char> bytes;
    for(int i=0;i<2;i++) {
        unsigned char payload[]={1,2,3,4,5,6};
        ogg_packet packet={};
        packet.packet=payload; packet.bytes=sizeof(payload); packet.b_o_s=i==0;
        packet.e_o_s=i==1&&eos; packet.granulepos=i*100; packet.packetno=i;
        assert(ogg_stream_packetin(&os,&packet)==0);
        ogg_page p;
        while(ogg_stream_flush(&os,&p)) {
            bytes.insert(bytes.end(),p.header,p.header+p.header_len);
            bytes.insert(bytes.end(),p.body,p.body+p.body_len);
        }
    }
    ogg_stream_clear(&os); return bytes;
}
static bool check(const std::vector<unsigned char> &bytes,bool badCrc=false,bool cancel=false,uint64_t size=0) {
    FILE *f=tmpfile(); assert(f);
    if(!bytes.empty()) assert(fwrite(bytes.data(),1,bytes.size(),f)==bytes.size());
    rewind(f);
    const uLong crc=crc32(crc32(0L,Z_NULL,0),bytes.data(),(uInt)bytes.size());
    bool ok=shieldogg::validate(f,size?size:bytes.size(),crc^(badCrc?1u:0u),[&](){return cancel;},[](uint64_t,uint64_t){});
    fclose(f); return ok;
}
int main() {
    const auto good=generate(42);
    assert(check(good));
    auto broken=good; broken.back()^=1; assert(!check(broken));
    broken=good; broken.pop_back(); assert(!check(broken));
    assert(!check(generate(42,false)));
    assert(!check(good,true));
    assert(!check(good,false,true));
    assert(!check(good,false,false,good.size()+1));
    broken=good; broken.push_back(1); assert(!check(broken));
    broken=good; broken.insert(broken.begin(),1); assert(!check(broken));
    assert(!check({}));
    auto chained=good; const auto more=generate(43);
    chained.insert(chained.end(),more.begin(),more.end()); assert(check(chained));
    std::cout<<"Ogg CRC, readback, truncation, chaining, size, cancellation: 11 cases PASS\n";
}
