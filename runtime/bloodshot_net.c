/* GPL-3.0-or-later. Socket I/O and compression stay off the emulation and audio threads. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "zlib/zlib.h"
#include "bloodshot_net.h"
#include "bloodshot_snapshot.h"
static SDL_mutex *lock,*audio_lock;
static SDL_cond *wake;
static uint32_t input_generation;
/* Bound the number of frames already committed to TCP. The host can keep
 * simulating while a slow link drains. Only the newest pending state is kept.
 * Allow a full round trip of frames plus a small jitter margin. */
static struct {
 uint32_t sent,ack,stamp[64],best_ms,window;
} flight;
static int bs_acknowledge(uint32_t ack){
 uint32_t advanced=ack-flight.ack;
 if(advanced>flight.sent-flight.ack)return 0;
 if(advanced){
  uint32_t ms=SDL_GetTicks()-flight.stamp[ack%64];
  if(ms<flight.best_ms){
   flight.best_ms=ms;
   flight.window=ms>=960?64:3+(ms+15)/16;
  }
  flight.ack=ack;
  SDL_CondSignal(wake);
 }
 return 1;
}
static void bs_input_changed(void){
 input_generation++;
 SDL_CondSignal(wake);
}
static SDL_Thread *worker;
static SDL_atomic_t status,stopping,guest_stream,connection_stop,guest_ready;
void bs_net_guest_idle(void){if(bs_net_status()==2 && !bs_net_host())SDL_AtomicSet(&guest_ready,1);}
int bs_net_guest_ready(void){return SDL_AtomicGet(&guest_ready);}
int bs_net_guest_stream(void){return SDL_AtomicGet(&guest_stream);}
static int friendly_fire=1;
int bs_net_friendly_fire(void){return friendly_fire;}
void bs_net_set_friendly_fire(int enabled){friendly_fire=!!enabled;}
static int host_paused;static int hosting;static unsigned port_number;static uint32_t build_id;
static char address[64],message[128];
static bs_net_input local_input,remote_input;
static bs_net_snapshot latest;
static bs_chat_log chat_history;static uint32_t remote_chat_seen;
static void bs_chat_append(bs_chat_log *log,unsigned sender,const char *text){
 uint32_t id=++log->count;bs_chat_message *m=&log->messages[(id-1)%BS_CHAT_HISTORY];memset(m,0,sizeof(*m));m->serial=id;m->sender=sender;
 for(unsigned i=0;i<BS_CHAT_LENGTH && text[i];i++)m->text[i]=(unsigned char)text[i]>=32 && (unsigned char)text[i]<=126?text[i]:'?';
}
int bs_net_chat_send(const char *text){
 if(bs_net_status()!=2 || !text || !text[0] || strlen(text)>BS_CHAT_LENGTH)return 0;
 int visible=0;for(const char *p=text;*p;p++)if(*p!=' ')visible=1;if(!visible)return 0;
 SDL_LockMutex(lock);
 if(!hosting && (uint32_t)(local_input.chat.count-latest.chat_ack)>=BS_CHAT_HISTORY){SDL_UnlockMutex(lock);return 0;}
 bs_chat_append(hosting?&chat_history:&local_input.chat,hosting?1:2,text);
 if(!hosting)bs_input_changed();
 SDL_UnlockMutex(lock);return 1;
}
void bs_net_chat_read(bs_chat_log *out){memset(out,0,sizeof(*out));if(!lock)return;SDL_LockMutex(lock);*out=hosting?chat_history:latest.chat;SDL_UnlockMutex(lock);for(unsigned i=0;i<BS_CHAT_HISTORY;i++)out->messages[i].text[BS_CHAT_LENGTH]=0;}

static uint32_t published,received,consumed;
#include "bloodshot_nat.h"
static SDL_AudioDeviceID guest_audio;
static uint64_t audio_received,audio_played;static unsigned audio_underruns;static float audio_fade;
static int16_t audio_ring[65536],music_ring[65536];
static SDL_atomic_t music_volume={100},sfx_volume={100};
void bloodshot_set_volumes(int music,int sfx){SDL_AtomicSet(&music_volume,music<0?0:music>100?100:music);SDL_AtomicSet(&sfx_volume,sfx<0?0:sfx>100?100:sfx);}
float bloodshot_music_gain(void){return SDL_AtomicGet(&music_volume)/100.0f;}
float bloodshot_sfx_gain(void){return SDL_AtomicGet(&sfx_volume)/100.0f;}static unsigned audio_read,audio_write;static int audio_primed;
int bs_net_mix_audio(void *stream,int bytes,int floating,int rate){
 if(!bs_net_guest_stream())return 0;memset(stream,0,bytes);if(bs_net_status()!=2)return 1;SDL_LockMutex(audio_lock);
 float mg=bloodshot_music_gain(),sg=bloodshot_sfx_gain();
 static double position;unsigned available=audio_write-audio_read;if(!audio_primed && available>=6144){audio_primed=1;position=0;audio_fade=0;}
 if(audio_primed){int frames=bytes/(floating?8:4);for(int i=0;i<frames;i++){
  if(audio_write-audio_read<4){audio_primed=0;audio_underruns++;break;}
  audio_fade+=1.0f/128;if(audio_fade>1)audio_fade=1;float fade=audio_fade;if(audio_write-audio_read<256)fade*=(audio_write-audio_read)/256.0f;
  for(int c=0;c<2;c++){float sample=(1-position)*audio_ring[(audio_read+c)&65535]+position*audio_ring[(audio_read+2+c)&65535];
   sample=sample*sg+mg*((1-position)*music_ring[(audio_read+c)&65535]+position*music_ring[(audio_read+2+c)&65535]);sample=32767*bs_audio_soft_limit(sample/32767);
   sample*=fade;
   if(floating)((float *)stream)[i*2+c]=sample/32768.0f;else ((int16_t *)stream)[i*2+c]=(int16_t)sample;}
  /* Clock drift must not empty the queue or trigger abrupt chunk drops.
     Adjust by at most 2%, gently chasing a 64 ms stereo queue. */
  double drift=((double)(audio_write-audio_read)-6144)/307200.0;
  if(drift>.02)drift=.02;if(drift<-.02)drift=-.02;
  position+=(48000.0/rate)*(1+drift);unsigned step=(unsigned)position;position-=step;audio_read+=step*2;audio_played+=2;
 }}SDL_UnlockMutex(audio_lock);return 1;
}
void bs_net_audio(const float *music,const float *samples,int count,int channels,int rate){
 if(bs_net_status()!=2 || !hosting || channels!=2 || rate!=48000)return;
 SDL_LockMutex(audio_lock);
 for(int i=0;i<count;i++){float v=samples[i]*32767;if(v>32767)v=32767;if(v< -32768)v=-32768;unsigned index=(audio_write++)&65535;audio_ring[index]=(int16_t)v;v=music[i]*32767;if(v>32767)v=32767;if(v< -32768)v=-32768;music_ring[index]=(int16_t)v;}
 if(audio_write-audio_read>32768)audio_read=audio_write-32768;SDL_UnlockMutex(audio_lock);
}
void bs_net_set_paused(int paused){if(!lock)return;SDL_LockMutex(lock);host_paused=!!paused;SDL_UnlockMutex(lock);}

static void fail(const char *s){fprintf(stderr,"Network error: %s (socket=%d)\n",s,WSAGetLastError());fflush(stderr);SDL_LockMutex(lock);snprintf(message,sizeof(message),"%s",s);SDL_UnlockMutex(lock);SDL_AtomicSet(&status,-1);}
int bs_net_status(void){return SDL_AtomicGet(&status);}
int bs_net_host(void){return hosting;}
const char *bs_net_message(void){static char copy[128];if(!lock)return "offline";SDL_LockMutex(lock);memcpy(copy,message,sizeof(copy));SDL_UnlockMutex(lock);return copy;}
static int ready(SOCKET s,int writing){
 fd_set set;FD_ZERO(&set);FD_SET(s,&set);struct timeval t={0,100000};
 return select(0,writing?NULL:&set,writing?&set:NULL,NULL,&t)>0;
}
static int transfer(SOCKET s,void *data,unsigned size,int writing){
 unsigned done=0;Uint32 start=SDL_GetTicks();
 while(done<size && !SDL_AtomicGet(&stopping) && !SDL_AtomicGet(&connection_stop)){
  if(SDL_GetTicks()-start>10000)return 0;
  if(!ready(s,writing))continue;
  int n=writing?send(s,(char *)data+done,size-done,0):recv(s,(char *)data+done,size-done,0);
  if(n==SOCKET_ERROR && WSAGetLastError()==WSAEWOULDBLOCK)continue;
  if(n<=0)return 0;done+=n;start=SDL_GetTicks();
 }return done==size;
}
static int packet(SOCKET s,unsigned type,const void *data,unsigned bytes){
 uint32_t h[3]={htonl(0x42534331),htonl(type),htonl(bytes)};
 if(bytes<=256){
  uint8_t small[sizeof(h)+256];
  memcpy(small,h,sizeof(h));memcpy(small+sizeof(h),data,bytes);
  return transfer(s,small,sizeof(h)+bytes,1);
 }
 return transfer(s,h,sizeof(h),1)&&transfer(s,(void *)data,bytes,1);
}
static int receive(SOCKET s,unsigned expected,void *data,unsigned max,unsigned *length){
 uint32_t h[3];if(!transfer(s,h,sizeof(h),0))return 0;
 unsigned n=ntohl(h[2]);if(ntohl(h[0])!=0x42534331 || ntohl(h[1])!=expected || !n || n>max)return 0;
 if(!transfer(s,data,n,0))return 0;*length=n;return 1;
}
static int input_stream(void *data){
 SOCKET s=(SOCKET)(uintptr_t)data;
 uint32_t last_input=~0u,last_ack=0,last_chat=0;
 bs_net_input in={0};
 const unsigned controls=offsetof(bs_net_input,chat);
 while(!SDL_AtomicGet(&stopping) && !SDL_AtomicGet(&connection_stop)){
  unsigned n;
  if(hosting){
   if(!receive(s,3,&in,sizeof(in),&n) ||
      (n!=sizeof(in.ack) && n!=controls && n!=sizeof(in)) || in.held>>23)break;
   SDL_LockMutex(lock);
   if(!bs_acknowledge(in.ack)){SDL_UnlockMutex(lock);break;}
   if(n==sizeof(in.ack)){SDL_UnlockMutex(lock);continue;}
   remote_input=in;
   uint32_t count=in.chat.count-remote_chat_seen;if(count>BS_CHAT_HISTORY)count=BS_CHAT_HISTORY;
   for(uint32_t i=count;i>0;i--){uint32_t id=in.chat.count-i+1;bs_chat_message *m=&in.chat.messages[(id-1)%BS_CHAT_HISTORY];m->text[BS_CHAT_LENGTH]=0;if(m->serial==id && m->text[0])bs_chat_append(&chat_history,2,m->text);}
   remote_chat_seen=in.chat.count;SDL_UnlockMutex(lock);
  }else{
   /* Wake on a control change rather than waiting for the next 16 ms poll.
    * Unchanged controls only require a frame receipt (or an idle heartbeat). */
   SDL_LockMutex(lock);
   if(last_input==input_generation && last_ack==received)
    SDL_CondWaitTimeout(wake,lock,250);
   n=sizeof(in.ack);
   if(last_input!=input_generation){
    in=local_input;
    n=in.chat.count==last_chat?controls:sizeof(in);
    last_chat=in.chat.count;
    last_input=input_generation;
   }
   in.ack=last_ack=received;
   SDL_UnlockMutex(lock);
   if(!packet(s,3,&in,n))break;
   if(n>sizeof(in.ack))SDL_Delay(2);
  }
 }
 SDL_AtomicSet(&connection_stop,1);return 0;
}
static int run(void *unused){
 SOCKET server=INVALID_SOCKET,s=INVALID_SOCKET;u_long nonblock=1;
 server=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);if(server==INVALID_SOCKET){fail("cannot create socket");return 0;}
 ioctlsocket(server,FIONBIO,&nonblock);
 struct sockaddr_in addr={0};addr.sin_family=AF_INET;addr.sin_port=htons(port_number);
 if(hosting){
  addr.sin_addr.s_addr=htonl(INADDR_ANY);
  BOOL exclusive=TRUE;setsockopt(server,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(char *)&exclusive,sizeof(exclusive));
  if(bind(server,(struct sockaddr *)&addr,sizeof(addr)) || listen(server,1)){fail("port unavailable - close the other host");goto done;}
  fprintf(stderr,"Network listening TCP port %u\n",port_number);fflush(stderr);
  if(!getenv("BLOODSHOT_TEST_NET"))nat_worker=SDL_CreateThread(bs_nat_run,"Bloodshot router setup",NULL);
accept_peer:
  while(!SDL_AtomicGet(&stopping)){if(!ready(server,0))continue;s=accept(server,NULL,NULL);if(s!=INVALID_SOCKET)break;}
 }else{
  if(InetPtonA(AF_INET,address,&addr.sin_addr)!=1){fail("enter a valid IPv4 address");goto done;}
  int rc=connect(server,(struct sockaddr *)&addr,sizeof(addr));
  if(rc && WSAGetLastError()!=WSAEWOULDBLOCK){fail("connection failed");goto done;}
  Uint32 start=SDL_GetTicks();
  while(!SDL_AtomicGet(&stopping) && !ready(server,1)){if(SDL_GetTicks()-start>10000){fail("timed out - check host router and firewall");goto done;}}
  int error=0,len=sizeof(error);getsockopt(server,SOL_SOCKET,SO_ERROR,(char *)&error,&len);
  if(error){fail("cannot connect to that host");goto done;}s=server;server=INVALID_SOCKET;
 }
 if(s==INVALID_SOCKET)goto done;
 ioctlsocket(s,FIONBIO,&nonblock);BOOL yes=TRUE;setsockopt(s,IPPROTO_TCP,TCP_NODELAY,(char *)&yes,sizeof(yes));

 uint32_t hello[4]={htonl(BS_PROTOCOL),htonl(build_id),htonl(sizeof(bs_net_snapshot)),htonl(sizeof(bs_net_input))},peer[4]={0};unsigned n=0;char rejection[128]="";
 fprintf(stderr,"Network hello local: protocol=%u rom=%08x snapshot=%u input=%u\n",BS_PROTOCOL,build_id,(unsigned)sizeof(bs_net_snapshot),(unsigned)sizeof(bs_net_input));fflush(stderr);
 if(!packet(s,1,hello,sizeof(hello)))snprintf(rejection,sizeof(rejection),"handshake send failed - connection interrupted");
 else if(!receive(s,1,peer,sizeof(peer),&n))snprintf(rejection,sizeof(rejection),"handshake incomplete - disconnected or timed out");
 else if(n!=sizeof(peer))snprintf(rejection,sizeof(rejection),"invalid handshake size - not a compatible game");
 else{
  fprintf(stderr,"Network hello peer: protocol=%lu rom=%08lx snapshot=%lu input=%lu\n",ntohl(peer[0]),ntohl(peer[1]),ntohl(peer[2]),ntohl(peer[3]));fflush(stderr);
  if(peer[0]!=hello[0])snprintf(rejection,sizeof(rejection),"network version mismatch - local %u remote %lu",BS_PROTOCOL,ntohl(peer[0]));
  else if(peer[1]!=hello[1])snprintf(rejection,sizeof(rejection),"game data differs - check both complete packages");
  else if(peer[2]!=hello[2] || peer[3]!=hello[3])snprintf(rejection,sizeof(rejection),"runtime format differs - replace complete package");
 }
 if(rejection[0]){
  fprintf(stderr,"Network handshake rejected: %s\n",rejection);fflush(stderr);
  if(hosting && !SDL_AtomicGet(&stopping)){
   closesocket(s);s=INVALID_SOCKET;
   SDL_LockMutex(lock);snprintf(message,sizeof(message),"%s",rejection);SDL_UnlockMutex(lock);
   /* Keep the listener and router lease alive for a corrected join attempt. */
   goto accept_peer;
  }
  fail(rejection);goto done;
 }
 SDL_LockMutex(lock);snprintf(message,sizeof(message),"connected");SDL_UnlockMutex(lock);if(!hosting)SDL_AtomicSet(&guest_stream,1);SDL_AtomicSet(&status,2);fprintf(stderr,"Network handshake complete: %s\n",hosting?"host":"guest");fflush(stderr);

 bs_net_snapshot *frame=calloc(1,sizeof(*frame));
 bs_net_snapshot *previous=hosting?calloc(1,sizeof(*previous)):NULL;
 unsigned long cap=compressBound(BS_PACKET_MAX);
 uint8_t *zip=malloc(cap),*delta=malloc(BS_PACKET_MAX);
 if(!frame || (hosting && !previous) || !zip || !delta){fail("not enough memory");goto release_buffers;}
 SDL_Thread *inputs=SDL_CreateThread(input_stream,"Bloodshot input stream",(void *)(uintptr_t)s);
 if(!inputs){fail("cannot start input stream");goto release_buffers;}
 uint32_t sent=0,frames=0;Uint32 stream_start=SDL_GetTicks();
 while(!SDL_AtomicGet(&stopping) && !SDL_AtomicGet(&connection_stop)){
  if(hosting){
   SDL_LockMutex(lock);
   if(flight.sent!=flight.ack && SDL_GetTicks()-flight.stamp[(flight.ack+1)%64]>10000){
    SDL_UnlockMutex(lock);break;
   }
   if(published==sent || flight.sent-flight.ack>=flight.window){
    SDL_CondWaitTimeout(wake,lock,50);
    SDL_UnlockMutex(lock);continue;
   }
   sent=published;
   memcpy(frame,&latest,BS_STATE_SIZE);
   SDL_UnlockMutex(lock);
   SDL_LockMutex(audio_lock);
   unsigned available=audio_write-audio_read;
   if(available>16384)available=16384;
   frame->audio_count=available;
   for(unsigned i=0;i<available;i++){
    unsigned index=(audio_read++)&65535;
    frame->audio[i]=audio_ring[index];frame->music[i]=music_ring[index];
   }
   SDL_UnlockMutex(audio_lock);
   size_t bytes=bs_pack_frame(delta,frame,previous);
   unsigned long len=cap;
   if(compress2(zip,&len,delta,bytes,1)!=Z_OK)break;
   SDL_LockMutex(lock);
   flight.sent++;
   flight.stamp[flight.sent%64]=SDL_GetTicks();
   SDL_UnlockMutex(lock);
   if(!packet(s,2,zip,len))break;
   bs_net_snapshot *swap=previous;previous=frame;frame=swap;
   frames++;
  }else{
   if(!receive(s,2,zip,cap,&n))break;
   unsigned long len=BS_PACKET_MAX;
   if(uncompress(delta,&len,zip,n)!=Z_OK || !bs_unpack_frame(frame,delta,len))break;
   SDL_LockMutex(lock);
   memcpy(&latest,frame,BS_STATE_SIZE);
   received++;
   SDL_CondSignal(wake);
   SDL_UnlockMutex(lock);
   SDL_LockMutex(audio_lock);
   audio_received+=frame->audio_count;for(unsigned i=0;i<frame->audio_count;i++){unsigned index=(audio_write++)&65535;audio_ring[index]=frame->audio[i];music_ring[index]=frame->music[i];}
   if(audio_write-audio_read>32768){audio_read=audio_write-8192;audio_primed=0;}SDL_UnlockMutex(audio_lock);frames++;
  }
 }
 SDL_AtomicSet(&connection_stop,1);SDL_WaitThread(inputs,NULL);
 fprintf(stderr,"Network stream: %u frames in %u ms\n",frames,SDL_GetTicks()-stream_start);
 if(!SDL_AtomicGet(&stopping))fail("player disconnected or connection lost");
release_buffers:
 free(frame);free(previous);free(zip);free(delta);
done:
 if(s!=INVALID_SOCKET)closesocket(s);if(server!=INVALID_SOCKET)closesocket(server);return 0;
}
void bs_net_stop(void){if(worker && getenv("BLOODSHOT_TEST_NET"))fprintf(stderr,"Network audio received=%llu played=%llu underruns=%u\n",(unsigned long long)audio_received,(unsigned long long)audio_played,audio_underruns);SDL_AtomicSet(&stopping,1);if(worker){SDL_WaitThread(worker,NULL);worker=NULL;}if(nat_worker){SDL_WaitThread(nat_worker,NULL);nat_worker=NULL;}if(guest_audio){SDL_CloseAudioDevice(guest_audio);guest_audio=0;}SDL_AtomicSet(&status,0);}
int bs_net_start(int host,const char *ip,unsigned port,uint32_t build){
 bs_net_stop();SDL_AtomicSet(&guest_ready,0);SDL_AtomicSet(&connection_stop,0);SDL_AtomicSet(&guest_stream,0);
 if(!lock){WSADATA w;if(WSAStartup(MAKEWORD(2,2),&w))return 0;lock=SDL_CreateMutex();}
 if(!audio_lock)audio_lock=SDL_CreateMutex();
 if(!wake)wake=SDL_CreateCond();
 if(!lock || !audio_lock || !wake)return 0;
 memset(&flight,0,sizeof(flight));flight.window=8;flight.best_ms=UINT32_MAX;
 input_generation=0;
 if(!host && ip){char parsed[64];unsigned parsed_port;
  if(!bs_net_parse_endpoint(ip,parsed,sizeof(parsed),&parsed_port))return 0;
  if(strchr(ip,':'))port=parsed_port;
 }
 if(!port || port>65535)return 0;hosting=!!host;port_number=port;build_id=build;snprintf(address,sizeof(address),"%s",ip?ip:"");char *colon=strchr(address,':');if(colon)*colon=0;
 public_endpoint[0]=lan_endpoint[0]=0;snprintf(route_message,sizeof(route_message),"checking public ip and router setup");static int cleanup_registered;if(!cleanup_registered++){atexit(bs_net_stop);}
 memset(&chat_history,0,sizeof(chat_history));remote_chat_seen=0;memset(&local_input,0,sizeof(local_input));memset(&remote_input,0,sizeof(remote_input));published=received=consumed=0;audio_read=audio_write=audio_primed=0;audio_received=audio_played=0;audio_underruns=0;memset(&latest,0,sizeof(latest));
 if(host)snprintf(message,sizeof(message),"waiting for player on port %u",port);else snprintf(message,sizeof(message),"connecting");SDL_AtomicSet(&stopping,0);SDL_AtomicSet(&status,1);
 worker=SDL_CreateThread(run,"Bloodshot direct IP",NULL);if(!worker){fail("cannot start network thread");return 0;}return 1;
}
void bs_net_button(int action,int down){
 if(!lock || action<0 || action>=23)return;
 SDL_LockMutex(lock);
 uint32_t b=1u<<action;
 if(!!(local_input.held&b)!=!!down){
  if(down){local_input.press[action]++;local_input.held|=b;}
  else local_input.held&=~b;
  bs_input_changed();
 }
 SDL_UnlockMutex(lock);
}
void bs_net_mouse(int x,int y){
 if(!lock || (!x && !y))return;
 SDL_LockMutex(lock);
 local_input.yaw=(uint32_t)local_input.yaw+(uint32_t)x;
 local_input.pitch=(uint32_t)local_input.pitch+(uint32_t)y;
 bs_input_changed();
 SDL_UnlockMutex(lock);
}
void bs_net_input_get(bs_net_input *in){if(!lock){memset(in,0,sizeof(*in));return;}SDL_LockMutex(lock);*in=hosting?remote_input:local_input;SDL_UnlockMutex(lock);}
void bs_net_publish(const bs_net_snapshot *s){
 if(bs_net_status()!=2 || !hosting)return;
 SDL_LockMutex(lock);
 memcpy(&latest,s,BS_STATE_SIZE);
 latest.chat=chat_history;latest.chat_ack=remote_chat_seen;latest.paused=host_paused;
 published++;SDL_CondSignal(wake);
 SDL_UnlockMutex(lock);
}
int bs_net_receive(bs_net_snapshot *s){
 if(!lock || hosting)return 0;
 SDL_LockMutex(lock);
 int fresh=received!=consumed;
 if(fresh){memcpy(s,&latest,BS_STATE_SIZE);consumed=received;}
 SDL_UnlockMutex(lock);
 return fresh;
}

int bs_net_parse_endpoint(const char *text,char *ip,unsigned capacity,unsigned *port){
 if(!text || !capacity || strlen(text)>21)return 0;const char *colon=strchr(text,':');unsigned length=colon?(unsigned)(colon-text):strlen(text);
 if(!length || length>=capacity)return 0;memcpy(ip,text,length);ip[length]=0;struct in_addr a;if(InetPtonA(AF_INET,ip,&a)!=1)return 0;
 *port=27860;if(colon){char *end;unsigned long n=strtoul(colon+1,&end,10);if(!colon[1] || *end || n<1 || n>65535)return 0;for(const char *c=colon+1;*c;c++)if(*c<'0'||*c>'9')return 0;*port=n;}return 1;
}

int bs_net_host_paused(void){if(!lock || hosting || bs_net_status()!=2)return 0;SDL_LockMutex(lock);int paused=latest.paused;SDL_UnlockMutex(lock);return paused;}
