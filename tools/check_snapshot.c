/* GPL-3.0-or-later. Exercise the exact codec used by both network workers. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "../runtime/bloodshot_snapshot.h"

static bs_net_snapshot original, sent, receiver, bad;
static uint8_t bytes[BS_PACKET_MAX];
static uint32_t seed=68;
static uint32_t next_value(void){
 seed=1664525u*seed+1013904223u;
 return seed;
}
static size_t check(void){
 size_t n=bs_pack_frame(bytes,&original,&sent);
 assert(n<=BS_PACKET_MAX);
 assert(bs_unpack_frame(&receiver,bytes,n));
 assert(!memcmp(&receiver,&original,BS_STATE_SIZE));
 assert(!memcmp(receiver.audio,original.audio,original.audio_count*2));
 assert(!memcmp(receiver.music,original.music,original.audio_count*2));
 sent=original;
 return n;
}
int main(void){
 assert(check()==BS_DELTA_MAP_SIZE);
 memset(&original,0x55,sizeof(original));
 original.audio_count=16384;
 original.sound_count=64;
 assert(check()==BS_PACKET_MAX);
 for(unsigned i=0;i<500;i++){
  /* Several host publications may be coalesced before the next send. */
  for(unsigned j=0;j<300;j++)
   ((uint8_t *)&original)[next_value()%BS_STATE_SIZE]^=(uint8_t)(next_value()>>24);
  original.frame+=1+i%5;
  original.audio_count=i%3==0?4096:0;
  original.sound_count=i%65;
  original.team_dead=i%2;
  for(unsigned j=0;j<original.audio_count;j++){
   original.audio[j]=next_value();
   original.music[j]=next_value();
  }
  check();
 }
 assert(check()==BS_DELTA_MAP_SIZE);
 original.frame++;
 size_t n=bs_pack_frame(bytes,&original,&sent);
 assert(n>BS_DELTA_MAP_SIZE);
 for(size_t len=BS_DELTA_MAP_SIZE-1;len<n;len++){
  bad=sent;
  assert(!bs_unpack_frame(&bad,bytes,len));
 }
 bad=sent;
 assert(!bs_unpack_frame(&bad,bytes,n+1));
 bad=sent;
 bad.audio_count=16386;
 assert(!bs_unpack_frame(&bad,bytes,n));
 bad=sent;
 bad.sound_count=65;
 assert(!bs_unpack_frame(&bad,bytes,n));
 puts("PASS lossless snapshots, coalescing, audio, invalid sizes and counts");
 return 0;
}
