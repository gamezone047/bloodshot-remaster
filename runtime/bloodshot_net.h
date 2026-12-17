/* Direct-IP two-player transport. GPL-3.0-or-later. */
#ifndef BLOODSHOT_NET_H
#define BLOODSHOT_NET_H
#include <stdint.h>
static inline float bs_audio_soft_limit(float x){if(!(x<1e10f && x> -1e10f))return 0;float a=x<0?-x:x;if(a<=.8f)return x;float d=a-.8f;float y=.8f+.18f*d/(.18f+d);return x<0?-y:y;}
/* Protocol 40 uses little-endian fields on Windows. The chat tail is optional. */
#define BS_PROTOCOL 40
#define BS_CHAT_HISTORY 16
#define BS_CHAT_LENGTH 80
typedef struct {uint32_t serial,sender;char text[BS_CHAT_LENGTH+1];} bs_chat_message;
typedef struct {uint32_t count;bs_chat_message messages[BS_CHAT_HISTORY];} bs_chat_log;
int bs_net_chat_send(const char *text);
void bs_net_chat_read(bs_chat_log *out);
typedef struct {uint32_t ack,held,press[23];int32_t yaw,pitch;bs_chat_log chat;} bs_net_input;
typedef struct {
 bs_chat_log chat;uint32_t chat_ack;
 uint32_t cheats[2];
 uint16_t ram[32768];uint8_t vram[65536],regs[32];uint16_t vsram[64];
 uint32_t colors[256],native[256*240];
 int32_t ack_yaw,ack_pitch;float player_jump[2];uint32_t player_crouch[2],player_weapon[2];
 int32_t pitch,host_pitch;float eye,host_eye;uint32_t shots,frame;
 uint32_t sounds[64],sound_count;
 uint8_t particles[512*44],pickups[512];
 uint32_t audio_count,paused,team_dead;int16_t audio[16384],music[16384];
} bs_net_snapshot;
/* 0 offline, 1 listening/connecting, 2 connected, -1 error/disconnected. */
int bs_net_start(int host,const char *ip,unsigned port,uint32_t build);
void bs_net_stop(void);
int bs_net_status(void);
int bs_net_host(void);
int bs_net_friendly_fire(void);
void bs_net_set_friendly_fire(int enabled);
const char *bs_net_message(void);
void bs_net_button(int action,int down);
void bs_net_mouse(int x,int y);
void bs_net_input_get(bs_net_input *input);
void bs_net_publish(const bs_net_snapshot *state);
int bs_net_receive(bs_net_snapshot *state);
void bs_net_audio(const float *music,const float *samples,int count,int channels,int rate);
void bs_net_set_paused(int paused);
const char *bs_net_public_endpoint(void);
const char *bs_net_lan_endpoint(void);
const char *bs_net_route_message(void);
int bs_net_parse_endpoint(const char *,char *,unsigned,unsigned *);
int bs_net_guest_stream(void);
void bs_net_guest_idle(void);
int bs_net_guest_ready(void);
int bs_net_mix_audio(void *,int,int,int);
int bs_net_host_paused(void);
void bloodshot_preload_audio(void);
void bloodshot_set_volumes(int music,int sfx);
float bloodshot_music_gain(void);
float bloodshot_sfx_gain(void);
#endif
