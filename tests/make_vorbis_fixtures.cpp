#include <vorbis/vorbisenc.h>
#include <ogg/ogg.h>
#include <cstdio>
#include <cstdlib>
#include <cassert>
#include <cmath>
#include <algorithm>
#include <unistd.h>
static void writePage(FILE *f,ogg_page &p) {
    assert(fwrite(p.header,1,p.header_len,f)==(size_t)p.header_len);
    assert(fwrite(p.body,1,p.body_len,f)==(size_t)p.body_len);
}
static void writeStream(FILE *f,int serial,int channels,long rate,long frames) {
    vorbis_info vi; vorbis_info_init(&vi);
    assert(vorbis_encode_init_vbr(&vi,channels,rate,0.25f)==0);
    vorbis_comment vc; vorbis_comment_init(&vc);
    vorbis_comment_add_tag(&vc,"TITLE","Original synthetic test signal");
    vorbis_dsp_state vd; vorbis_block vb;
    assert(vorbis_analysis_init(&vd,&vi)==0);
    assert(vorbis_block_init(&vd,&vb)==0);
    ogg_stream_state os; assert(ogg_stream_init(&os,serial)==0);
    ogg_packet h,c,b; assert(vorbis_analysis_headerout(&vd,&vc,&h,&c,&b)==0);
    assert(ogg_stream_packetin(&os,&h)==0);
    assert(ogg_stream_packetin(&os,&c)==0);
    assert(ogg_stream_packetin(&os,&b)==0);
    ogg_page p;
    while(ogg_stream_flush(&os,&p)) writePage(f,p);
    long at=0;
    bool ended=false;
    while(!ended) {
        const long n=std::min<long>(1024,frames-at);
        if(n>0) {
            float **pcm=vorbis_analysis_buffer(&vd,(int)n); assert(pcm);
            for(int ch=0;ch<channels;ch++)
                for(long i=0;i<n;i++)
                    pcm[ch][i]=0.15f*(float)sin(6.283185307179586*(330+ch*110)*(at+i)/rate);
            assert(vorbis_analysis_wrote(&vd,(int)n)==0);
            at+=n;
        } else {
            assert(vorbis_analysis_wrote(&vd,0)==0);
            ended=true;
        }
        while(vorbis_analysis_blockout(&vd,&vb)==1) {
            assert(vorbis_analysis(&vb,nullptr)==0);
            assert(vorbis_bitrate_addblock(&vb)==0);
            ogg_packet op;
            while(vorbis_bitrate_flushpacket(&vd,&op)) {
                assert(ogg_stream_packetin(&os,&op)==0);
                while(ogg_stream_pageout(&os,&p)) writePage(f,p);
            }
        }
    }
    while(ogg_stream_flush(&os,&p)) writePage(f,p);
    ogg_stream_clear(&os); vorbis_block_clear(&vb); vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc); vorbis_info_clear(&vi);
}
int main(int argc,char **argv) {
    assert(argc==2);
    assert(chdir(argv[1])==0);
    FILE *f=fopen("mono.ogg","wb"); assert(f); writeStream(f,1,1,22050,12345); assert(fclose(f)==0);
    f=fopen("stereo.ogg","wb"); assert(f); writeStream(f,2,2,44100,22222); assert(fclose(f)==0);
    f=fopen("short.ogg","wb"); assert(f); writeStream(f,3,2,48000,17); assert(fclose(f)==0);
    f=fopen("chain.ogg","wb"); assert(f); writeStream(f,4,2,44100,12345); writeStream(f,5,2,44100,22222); assert(fclose(f)==0);
    f=fopen("mixed-rate.ogg","wb"); assert(f); writeStream(f,6,2,44100,12345); writeStream(f,7,2,48000,22222); assert(fclose(f)==0);
    f=fopen("mixed-channels.ogg","wb"); assert(f); writeStream(f,8,1,44100,12345); writeStream(f,9,2,44100,22222); assert(fclose(f)==0);
}
