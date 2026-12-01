#ifndef SHIELD_VORBIS_CHECK_H
#define SHIELD_VORBIS_CHECK_H
#include <tremor/ivorbisfile.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
namespace shieldvorbis {
// Takes ownership of f, even on failure. Decodes all compatible logical links.
template<class Cancel,class Progress>
bool validate(FILE *f,Cancel cancelled,Progress progress) {
    if(!f) return false;
    if(cancelled()) { fclose(f); return false; }
    OggVorbis_File check;
    if(ov_open(f,&check,nullptr,0)<0) { fclose(f); return false; }
    vorbis_info *info=ov_info(&check,0);
    bool ok=info && (info->channels==1 || info->channels==2) && info->rate>=8000 && info->rate<=96000;
    const int channels=ok?info->channels:0;
    const long rate=ok?info->rate:0;
    const long links=ov_streams(&check);
    if(links<=0) ok=false;
    for(long i=0;ok && i<links;i++) {
        const vorbis_info *link=ov_info(&check,(int)i);
        if(!link || link->channels!=channels || link->rate!=rate) ok=false;
    }
    const ogg_int64_t expected=ok?ov_pcm_total(&check,-1):0;
    if(ok && ov_pcm_seek(&check,0)!=0) ok=false;
    uint64_t frames=0;
    char *pcm=ok?(char*)malloc(8192):nullptr;
    if(!pcm || expected<=0) ok=false;
    while(ok && !cancelled()) {
        int stream=0;
        const long n=ov_read(&check,pcm,8192,&stream);
        if(n==0) break;
        if(n<0) { ok=false; break; }
        const vorbis_info *current=ov_info(&check,stream);
        if(!current || current->channels!=channels || current->rate!=rate || n%(channels*2)!=0) { ok=false; break; }
        const uint64_t decoded=(uint64_t)n/(channels*2);
        if(frames>(uint64_t)expected || decoded>(uint64_t)expected-frames) { ok=false; break; }
        frames+=decoded;
        progress(frames,(uint64_t)expected);
    }
    free(pcm); ov_clear(&check);
    return ok && !cancelled() && frames==(uint64_t)expected;
}
}
#endif
