/* GPL-3.0-or-later. Lossless co-op stream. Only the socket worker owns
 * the reference frame. TCP delivers every packet in order, even when the
 * renderer skips a frame. A new connection starts with a zero reference. */
#ifndef BLOODSHOT_SNAPSHOT_H
#define BLOODSHOT_SNAPSHOT_H
#include <stddef.h>
#include <string.h>
#include "bloodshot_net.h"

enum {
 BS_STATE_SIZE = offsetof(bs_net_snapshot,audio),
 BS_BLOCK = 64,
 BS_BLOCKS = (BS_STATE_SIZE + BS_BLOCK - 1) / BS_BLOCK,
 BS_DELTA_MAP_SIZE = (BS_BLOCKS + 7) / 8,
 BS_PACKET_MAX = BS_DELTA_MAP_SIZE + sizeof(bs_net_snapshot)
};

/* Decorrelate adjacent samples and the two stereo channels before zlib.
 * The right channel often matches the left, so its difference plane is
 * nearly free. Modulo 16-bit arithmetic preserves every bit of both mixes. */
static void bs_pack_audio(uint8_t *out,const int16_t *samples,unsigned count){
 unsigned frames=count/2;
 uint16_t last_left=0,last_side=0;
 for(unsigned i=0;i<frames;i++){
  uint16_t left=samples[2*i],side=(uint16_t)samples[2*i+1]-left;
  uint16_t dl=left-last_left,ds=side-last_side;
  out[i]=(uint8_t)dl;out[frames+i]=(uint8_t)(dl>>8);
  out[count+i]=(uint8_t)ds;out[count+frames+i]=(uint8_t)(ds>>8);
  last_left=left;last_side=side;
 }
}

static void bs_unpack_audio(int16_t *samples,const uint8_t *in,unsigned count){
 unsigned frames=count/2;
 uint16_t left=0,side=0;
 for(unsigned i=0;i<frames;i++){
  left+=in[i]|(in[frames+i]<<8);
  side+=in[count+i]|(in[count+frames+i]<<8);
  samples[2*i]=(int16_t)left;
  samples[2*i+1]=(int16_t)(left+side);
 }
}

static size_t bs_pack_frame(uint8_t *packet,const bs_net_snapshot *frame,const bs_net_snapshot *previous){
 const uint8_t *src=(const uint8_t *)frame,*base=(const uint8_t *)previous;
 size_t pos=BS_DELTA_MAP_SIZE;
 memset(packet,0,BS_DELTA_MAP_SIZE);
 for(size_t block=0;block<BS_BLOCKS;block++){
  size_t offset=block*BS_BLOCK, size=BS_STATE_SIZE-offset;
  if(size>BS_BLOCK)size=BS_BLOCK;
  if(!memcmp(src+offset,base+offset,size))continue;
  packet[block/8]|=1u<<(block%8);
  for(size_t i=0;i<size;i++)packet[pos+i]=src[offset+i]^base[offset+i];
  pos+=size;
 }
 /* Audio consists of new samples, not changes to last frame's samples. */
 size_t bytes=frame->audio_count*sizeof(int16_t);
 bs_pack_audio(packet+pos,frame->audio,frame->audio_count);
 bs_pack_audio(packet+pos+bytes,frame->music,frame->audio_count);
 return pos+2*bytes;
}

/* On any error the entire connection and its private reference are discarded. */
static int bs_unpack_frame(bs_net_snapshot *frame,const uint8_t *packet,size_t length){
 if(length<BS_DELTA_MAP_SIZE || length>BS_PACKET_MAX)return 0;
 uint8_t *dest=(uint8_t *)frame;
 size_t pos=BS_DELTA_MAP_SIZE;
 for(size_t block=0;block<BS_BLOCKS;block++){
  if(!(packet[block/8]&(1u<<(block%8))))continue;
  size_t offset=block*BS_BLOCK,size=BS_STATE_SIZE-offset;
  if(size>BS_BLOCK)size=BS_BLOCK;
  if(size>length-pos)return 0;
  for(size_t i=0;i<size;i++)dest[offset+i]^=packet[pos+i];
  pos+=size;
 }
 if(frame->sound_count>64 || frame->audio_count>16384 || (frame->audio_count&1))return 0;
 size_t bytes=frame->audio_count*sizeof(int16_t);
 if(length-pos!=2*bytes)return 0;
 bs_unpack_audio(frame->audio,packet+pos,frame->audio_count);
 bs_unpack_audio(frame->music,packet+pos+bytes,frame->audio_count);
 return 1;
}
#endif
