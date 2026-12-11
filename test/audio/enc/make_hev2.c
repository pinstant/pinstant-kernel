// Synthetic stereo fixture encoder; tool only, no kernel dependency.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <math.h>
#include "aacenc_lib.h"
int main(int argc,char **argv){
 HANDLE_AACENCODER h=0; if(argc!=2||aacEncOpen(&h,0,2))return 1;
 if(aacEncoder_SetParam(h,AACENC_AOT,29)||aacEncoder_SetParam(h,AACENC_SAMPLERATE,48000)||aacEncoder_SetParam(h,AACENC_CHANNELMODE,MODE_2)||aacEncoder_SetParam(h,AACENC_BITRATE,32000)||aacEncoder_SetParam(h,AACENC_TRANSMUX,2)||aacEncEncode(h,0,0,0,0))return 2;
 AACENC_InfoStruct info={0};aacEncInfo(h,&info);FILE*f=fopen(argv[1],"wb");short pcm[8192];unsigned char encoded[16384];int pos=0;
 for(int loop=0;loop<100;loop++){
 int frames=pos<48000?(48000-pos<info.frameLength?48000-pos:info.frameLength):0;
 for(int i=0;i<frames;i++){pcm[2*i]=(short)(5000*sin(6.28318530718*997*(pos+i)/48000));pcm[2*i+1]=(short)(4000*sin(6.28318530718*701*(pos+i)/48000));}
 void *ip=pcm,*op=encoded;int iid=IN_AUDIO_DATA,oid=OUT_BITSTREAM_DATA,isz=frames*4,osz=sizeof encoded,ie=2,oe=1;
 AACENC_BufDesc in={1,&ip,&iid,&isz,&ie},out={1,&op,&oid,&osz,&oe};AACENC_InArgs ia={0};AACENC_OutArgs oa={0};ia.numInSamples=frames?frames*2:-1;
 AACENC_ERROR err=aacEncEncode(h,&in,&out,&ia,&oa);if(err==AACENC_ENCODE_EOF)break;if(err)return 3;fwrite(encoded,1,oa.numOutBytes,f);pos+=oa.numInSamples/2;
 }
 fclose(f);aacEncClose(&h);return 0;
}
