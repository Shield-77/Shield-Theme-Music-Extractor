#ifndef SHIELD_OGG_CHECK_H
#define SHIELD_OGG_CHECK_H
#include <ogg/ogg.h>
#include <zlib.h>
#include <cstdio>
#include <cstdint>
namespace shieldogg {
// Verify Ogg page CRCs, complete sequential logical streams, byte length,
// and readback CRC32. Vorbis codec validity is checked separately by Tremor.
template<class Cancel,class Progress>
bool validate(FILE *f,uint64_t expected,uLong expectedCrc,Cancel cancelled,Progress progress) {
    if(!f || !expected) return false;
    ogg_sync_state sync;
    if(ogg_sync_init(&sync)!=0) return false;
    bool ok=true, active=false, sawEnd=false;
    uint32_t serial=0, seq=0;
    uint64_t count=0;
    uLong crc=crc32(0L,Z_NULL,0);
    for(;;) {
        if(cancelled()) { ok=false; break; }
        char *buf=ogg_sync_buffer(&sync,32768);
        if(!buf) { ok=false; break; }
        const size_t n=fread(buf,1,32768,f);
        if(n==0) { if(ferror(f)) ok=false; break; }
        if(count>expected || n>expected-count) { ok=false; break; }
        crc=crc32(crc,(const Bytef*)buf,(uInt)n);
        count+=n;
        if(ogg_sync_wrote(&sync,(long)n)!=0) { ok=false; break; }
        ogg_page page;
        int result;
        while((result=ogg_sync_pageout(&sync,&page))!=0) {
            if(result<0 || cancelled() || ogg_page_version(&page)!=0) { ok=false; break; }
            const uint32_t pageSerial=(uint32_t)ogg_page_serialno(&page), pageSeq=(uint32_t)ogg_page_pageno(&page);
            if(!active) {
                if(!ogg_page_bos(&page) || ogg_page_continued(&page) || pageSeq!=0) { ok=false; break; }
                active=true; serial=pageSerial; seq=pageSeq;
            } else {
                if(ogg_page_bos(&page) || pageSerial!=serial || pageSeq!=seq+uint32_t(1)) { ok=false; break; }
                seq=pageSeq;
            }
            if(ogg_page_eos(&page)) { active=false; sawEnd=true; }
        }
        if(!ok) break;
        progress(count,expected);
    }
    ok=ok && !cancelled() && count==expected && crc==expectedCrc && sawEnd && !active && sync.fill==sync.returned;
    ogg_sync_clear(&sync);
    return ok;
}
}
#endif
