/* Bloodshot emulator-only camera, projectile height and input extension.
 * GPL-3.0-or-later, matching the host emulator. */
#include "genesis.h"
#include "render.h"
#include "render_audio.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>
#include "bloodshot_audio.h"
#include "bloodshot_net.h"
static int remote_pitch,remote_crouch,remote_slow,remote_dirty;
static double remote_z,remote_jump;
static unsigned remote_shots,net_sounds[64],net_sound_count;
static bs_net_snapshot bs_received_state;
static bs_net_input remote_previous;
static unsigned bs_eliminated;
extern int bloodshot_pending_yaw(void);
int bloodshot_team_dead(genesis_context *g){return bs_net_status()==2 && (bs_net_host()?bs_eliminated==3 && !g->work_ram[0x80c4/2] && !g->work_ram[0x8234/2]:bs_received_state.team_dead);}

static int pitch, crouch, slow_walk, jump_request, weapon_request=-1, wheel_request, weapon_dirty;
static double player_z, jump_velocity;
static uint16_t last_tick;
static int tick_valid;
static unsigned shot_serial;
typedef struct { int active, wall_blast; double z, dz; uint32_t owner; unsigned weapon; float trail_x,trail_y,trail_z; } shot_state;
static shot_state shots[32768];
static unsigned char grenade_gravity_remainder[32768];
typedef struct { unsigned h,material,wall; float u; uint8_t tex[64]; } column;
static column views[2][224];
typedef struct {unsigned wall;int start,length;float u0,u1,h0,h1;} wall_span;
static wall_span wall_spans[2][32768];
typedef struct {
 uint32_t texture; int width,height,flip,pivot_x,pivot_y,z,center_x,depth,fx,fy,wall_height;
 unsigned object; float world_x,world_y;uint8_t *mid;float sprite_scale;
} entity_view;
static entity_view entities[2][256];
static unsigned entity_count[2];
static int view_valid[2];
static double view_eye[2], view_slope[2];
static float view_px[2],view_py[2],view_sin[2],view_cos[2];
static unsigned scene_walls[2][512],scene_wall_count[2];
void bloodshot_restart_coop(genesis_context *g){
 bs_eliminated=0;player_z=jump_velocity=remote_z=remote_jump=0;crouch=remote_crouch=0;pitch=remote_pitch=0;
 jump_request=wheel_request=0;weapon_request=-1;tick_valid=0;memset(shots,0,sizeof(shots));memset(view_valid,0,sizeof(view_valid));
 bs_net_input_get(&remote_previous);g->header.soft_reset(&g->header);
}
static uint16_t rw(genesis_context *g,unsigned a) {return g->work_ram[(a&65535)/2];}
static uint32_t rl(genesis_context *g,unsigned a) {return (uint32_t)rw(g,a)<<16|rw(g,a+2);}
static void ww(genesis_context *g,unsigned a,unsigned v) {g->work_ram[(a&65535)/2]=v;}
static void wl(genesis_context *g,unsigned a,uint32_t v) {ww(g,a,v>>16);ww(g,a+2,v);}
static uint16_t mw(genesis_context *g,uint32_t a) {
 a&=0xFFFFFF; if(a<0x200000) return g->cart[a/2];
 if(a>=0xFF0000) return rw(g,a); return 0;
}
static uint8_t mb(genesis_context *g,uint32_t a) {uint16_t w=mw(g,a&~1);return a&1?w:w>>8;}
/* Network declaration precedes particle callbacks. */
#include "bloodshot_particles.h"
static double eye(void) {return player_z-(crouch?32:0);}
static double slope(void) {return tan(pitch*(6.283185307179586/16384.0));}
int bloodshot_enabled(void) {return getenv("BLOODSHOT_FREELOOK")!=NULL;}
void bloodshot_action(int action,int down) {
 if(!bloodshot_enabled()) return;
 if(action==20) {if(down)jump_request=1;}
 else if(action==21)crouch=down;
 else if(action==22 && down)pitch=0;
 else if(action==23)slow_walk=down;
 else if(action==30 && down)wheel_request++;
 else if(action==31 && down)wheel_request--;
 else if(action>=1 && action<=10 && down)weapon_request=action-1;
}
void bloodshot_pitch_input(genesis_context *g,int y,int sensitivity) {
 if(!bloodshot_enabled() || rw(g,0xC8F6)!=2)return;
 long long next=(long long)pitch+(long long)y*sensitivity;
 pitch=next>2048?2048:next< -2048?-2048:next;
}
static void select_weapon(genesis_context *g,int id) {
 uint32_t pointer=0;
 if(id) {
  for(unsigned p=0x812C;p<=0x81B4;p+=8) if(rw(g,p)==id) {pointer=0xFFFF0000|p;break;}
  if(!pointer)return;
 }
 if(rl(g,0x81BC)==pointer)return;
 wl(g,0x81BC,pointer);ww(g,0x81C0,pointer?65535:0);weapon_dirty=1;
}
static void bs_remote_weapon(genesis_context *g,int id) {
 uint32_t pointer=0;
 if(id){for(unsigned p=0x829c;p<=0x8324;p+=8)if(rw(g,p)==id){pointer=0xffff0000|p;break;}if(!pointer)return;}
 if(rl(g,0x832c)==pointer)return;wl(g,0x832c,pointer);ww(g,0x8330,pointer?65535:0);remote_dirty=1;
}
static int bs_coop_host(void){return bs_net_status()==2 && bs_net_host();}
/* Each world pickup has one entitlement per player. Native effects stay unchanged. */
static uint8_t bs_pickups[512];static uint32_t bs_pickup_signature[512];
static uint16_t bs_pickup_saved[27];static unsigned bs_pickup_object,bs_pickup_player;
static unsigned bs_pickup_sig(genesis_context *g,unsigned a){return rw(g,a)*2654435761u ^ rl(g,a+14);}
static int bs_pickup_begin(genesis_context *g,unsigned a,unsigned player){
 if(a<0xff0000 || (a&65535)>=0x6000 || (a&65535)%54 || (player!=0xffff80c4 && player!=0xffff8234))return 0;
 unsigned slot=(a&65535)/54,signature=bs_pickup_sig(g,a);
 if((a&65535)==0x5eec && getenv("BLOODSHOT_TEST_NET_SCENARIO") && !strcmp(getenv("BLOODSHOT_TEST_NET_SCENARIO"),"pickups"))fprintf(stderr,"Pickup begin %x player=%x type=%u mask=%u\n",a,player,rw(g,a),bs_pickups[slot]);
 if(signature!=bs_pickup_signature[slot]){bs_pickups[slot]=0;bs_pickup_signature[slot]=signature;}
 if(rw(g,player)!=1 || (bs_pickups[slot]&(player==0xffff80c4?1:2)))return 0;
 bs_pickup_object=a;bs_pickup_player=player;memcpy(bs_pickup_saved,g->work_ram+(a&65535)/2,54);return 1;
}
static void bs_pickup_end(genesis_context *g){
 unsigned a=bs_pickup_object,slot=(a&65535)/54;
 if((a&65535)==0x5eec && getenv("BLOODSHOT_TEST_NET_SCENARIO") && !strcmp(getenv("BLOODSHOT_TEST_NET_SCENARIO"),"pickups"))fprintf(stderr,"Pickup end %x type=%u key1=%u key2=%u\n",a,rw(g,a),rw(g,0x8108),rw(g,0x8278));
 if(rw(g,a))return; /* Full health/inventory: the native routine did not collect it. */
 bs_pickups[slot]|=bs_pickup_player==0xffff80c4?1:2;
 if(bs_pickups[slot]!=3){
  memcpy(g->work_ram+(a&65535)/2,bs_pickup_saved,54);
  if((rl(g,0xc140)&65535)<(a&65535))wl(g,0xc140,0xffff0000|a);
 }
}
/* Console cheats belong to each player, never to the rendered HUD swap. */
static unsigned bs_cheats[2],bs_welcome_pending;
static uint16_t bs_inventory_before[2][72],bs_keys_before[2][18];
static unsigned bs_keys_dirty[2];
static uint32_t bs_selected_before[2];
static void bs_cheat_fill(genesis_context *g,unsigned player){
 unsigned base=player?0x8234:0x80c4;
 if(!(bs_cheats[player]&2) || rw(g,base)!=1)return;
 for(unsigned i=0;i<9;i++){unsigned p=base+0x44+i*4,key=i%3+1;if(rw(g,p)!=key){ww(g,p,key);ww(g,p+2,0);bs_keys_dirty[player]=1;}}
 for(unsigned id=1;id<=10;id++){
  unsigned entry=0;
  for(unsigned p=base+0x68;p<=base+0xf0;p+=8)if(rw(g,p)==id){entry=p;break;}
  if(!entry)for(unsigned p=base+0x68;p<=base+0xf0;p+=8)if(!rw(g,p)){entry=p;ww(g,p,id);ww(g,p+6,0);break;}
  if(entry)wl(g,entry+2,0x150000);
 }
}
static unsigned bs_cheat_toggle(genesis_context *g,unsigned player,unsigned bit){
 unsigned base=player?0x8234:0x80c4;
 if(bit==2 && !(bs_cheats[player]&2)){
  memcpy(bs_keys_before[player],g->work_ram+(base+0x44)/2,36);
  memcpy(bs_inventory_before[player],g->work_ram+(base+0x68)/2,144);
  bs_selected_before[player]=rl(g,base+0xf8);
 }
 bs_cheats[player]^=bit;
 if(bit==2){
  if(bs_cheats[player]&2)bs_cheat_fill(g,player);
  else{memcpy(g->work_ram+(base+0x44)/2,bs_keys_before[player],36);bs_keys_dirty[player]=1;memcpy(g->work_ram+(base+0x68)/2,bs_inventory_before[player],144);wl(g,base+0xf8,bs_selected_before[player]);ww(g,base+0xfc,bs_selected_before[player]?65535:0);}
  if(player)remote_dirty=1;else weapon_dirty=1;
 }
 /* Sound 0 is the native welcome cue used by ce92/cfac when a view opens. */
 if((bs_cheats[player]&bit) && bs_welcome_pending<8)bs_welcome_pending++;
 fprintf(stderr,"Console player=%u cheat=%u enabled=%u\n",player+1,bit,!!(bs_cheats[player]&bit));
 return bs_cheats[player];
}
unsigned bloodshot_cheat_state(void){return bs_net_status()==2 && !bs_net_host()?bs_received_state.cheats[1]:bs_cheats[0];}
int bloodshot_console_command(genesis_context *g,const char *cmd,char *reply,size_t size){
 if(!g || rw(g,0xc8f6)!=2){snprintf(reply,size,"start a game first");return 0;}
 unsigned player=bs_net_status()==2 && !bs_net_host();
 if(!strcmp(cmd,"sys101") || !strcmp(cmd,"sys102")){
  unsigned bit=!strcmp(cmd,"sys101")?1:2;
  if(rw(g,player?0x8234:0x80c4)!=1){snprintf(reply,size,"wait until you are alive");return 0;}
  if(player){bs_net_button(bit==1?21:22,1);bs_net_button(bit==1?21:22,0);snprintf(reply,size,"toggle requested - awaiting host");}
  else {unsigned state=bs_cheat_toggle(g,0,bit);snprintf(reply,size,bit==1?"god mode %s":"weapons ammo and keys %s",state&bit?"on":"off");}
  return 0;
 }
 if(!strncmp(cmd,"lvl",3)){
  unsigned level=0;const char *p=cmd+3;
  if(!*p){snprintf(reply,size,"use lvl1 through lvl12");return 0;}
  for(;*p;p++){if(*p<'0'||*p>'9'||level>12){level=0;break;}level=level*10+*p-'0';}
  if(level<1 || level>12){snprintf(reply,size,"use lvl1 through lvl12");return 0;}
  if(player){snprintf(reply,size,"only the host can change levels");return 0;}
  ww(g,0xc906,level);ww(g,0xc9c8,0xfffe);ww(g,0xc9c6,0);
  for(unsigned i=0;i<(bs_coop_host()?2u:1u);i++){unsigned b=i?0x8234:0x80c4;ww(g,b,1);ww(g,b+0x104,128);ww(g,b+0x106,128);if(!rw(g,b+0xfe))ww(g,b+0xfe,1);}
  bs_eliminated=0;memset(shots,0,sizeof(shots));memset(bs_pickups,0,sizeof(bs_pickups));memset(bs_pickup_signature,0,sizeof(bs_pickup_signature));memset(view_valid,0,sizeof(view_valid));
  player_z=jump_velocity=remote_z=remote_jump=0;pitch=remote_pitch=0;
  fprintf(stderr,"Console load level=%u\n",level);snprintf(reply,size,"loading level %u",level);return 1;
 }
 snprintf(reply,size,"unknown command - sys101 sys102 lvl1-lvl12");return 0;
}
static void bs_remote_input(genesis_context *g){
 bs_net_input in;bs_net_input_get(&in);unsigned held=0xffffffff,pressed=0xffffffff;
 static const unsigned bits[6]={0,1,2,3,4,6};
 for(unsigned i=0;i<6;i++){if(in.held&(1u<<i))held&=~(1u<<bits[i]);if(in.press[i]!=remote_previous.press[i])pressed&=~(1u<<bits[i]);}
 wl(g,0x8080,held);wl(g,0x8090,pressed);
 int32_t yaw=(uint32_t)in.yaw-(uint32_t)remote_previous.yaw,dy=(uint32_t)in.pitch-(uint32_t)remote_previous.pitch;
 if(yaw>8191)yaw=8191;if(yaw< -8191)yaw=-8191;if(dy>4096)dy=4096;if(dy< -4096)dy=-4096;
 ww(g,0x823a,(rw(g,0x823a)+yaw)&16383);remote_pitch+=dy;if(remote_pitch>2048)remote_pitch=2048;if(remote_pitch< -2048)remote_pitch=-2048;
 remote_crouch=!!(in.held&(1u<<7));remote_slow=!!(in.held&(1u<<8));
 if(in.press[6]!=remote_previous.press[6] && remote_z<=0)remote_jump=3.2;
 unsigned ticks=rw(g,0x806a);if(ticks>6)ticks=6;
 for(unsigned i=0;i<ticks;i++)if(remote_z>0 || remote_jump>0){remote_z+=remote_jump;remote_jump-=.18;if(remote_z<=0)remote_z=remote_jump=0;}
 for(unsigned i=11;i<21;i++)if(in.press[i]!=remote_previous.press[i])bs_remote_weapon(g,i-11);
 int wheel=in.press[9]!=remote_previous.press[9]?1:in.press[10]!=remote_previous.press[10]?-1:0;
 if(wheel){unsigned owned[19]={0},count=1,sel=rl(g,0x832c),id=sel?rw(g,sel):0,current=0;
  for(unsigned w=1;w<=18;w++)for(unsigned p=0x829c;p<=0x8324;p+=8)if(rw(g,p)==w){owned[count++]=w;break;}
  for(unsigned i=0;i<count;i++)if(owned[i]==id)current=i;bs_remote_weapon(g,owned[(current+count+wheel)%count]);}
 for(unsigned i=21;i<23;i++)if(((in.press[i]-remote_previous.press[i])&1) && rw(g,0x8234)==1)bs_cheat_toggle(g,1,i==21?1:2);
 remote_previous=in;
}
/* Perception uses level walls, not visibility of the player's camera. */
static int bs_enemy_los(genesis_context *g,float x,float y,float px,float py) {
 unsigned first=rl(g,0xc92a),last=rl(g,0xc930);
 if(first>=0x200000 || last<=first || last>0x200000 || (last-first)%20)return 0;
 float dx=px-x,dy=py-y;
 for(unsigned p=first;p<last;p+=20) {
  float wx=(int16_t)mw(g,p+6),wy=(int16_t)mw(g,p+8);
  float sx=(int16_t)mw(g,p+10)-wx,sy=(int16_t)mw(g,p+12)-wy;
  if(mb(g,p+14)){float opening=rw(g,0x8d46+16*mb(g,p+15))/4096.0f;
   wx+=(int16_t)mw(g,p+16)*opening;wy+=(int16_t)mw(g,p+18)*opening;}
  float den=dx*sy-dy*sx;if(fabsf(den)<.001f)continue;
  float ax=wx-x,ay=wy-y,t=(ax*sy-ay*sx)/den,u=(ax*dy-ay*dx)/den;
  if(t>.001f && t<.999f && u>=0 && u<=1)return 0;
 }
 return 1;
}
static void bs_alert_enemies(genesis_context *g) {
 if(rw(g,0xc90c))return;
 unsigned end=rl(g,0xc140)&65535;if(end>0x6000)return;
 unsigned nearest=0;
 for(unsigned a=0;a<=end;a+=54){
  unsigned type=rw(g,a);if(type<1 || type>19)continue;
  float x=(int16_t)rw(g,a+14),y=(int16_t)rw(g,a+16),best=1536.0f*1536.0f;nearest=0;
  for(unsigned base=0x80c4;base<=(bs_coop_host()?0x8234:0x80c4);base+=0x170){
   if(rw(g,base)!=1 || rw(g,base+0x124))continue;
   float px=(int16_t)rw(g,base+2),py=(int16_t)rw(g,base+4),dx=x-px,dy=y-py,d=dx*dx+dy*dy;
   if(d<best && bs_enemy_los(g,x,y,px,py)){best=d;nearest=0xffff0000|base;}
  }
  if(nearest)wl(g,a+0x12,nearest);
 }
}
void bloodshot_tick(genesis_context *g) {
 if(!bloodshot_enabled())return;
 uint16_t now=rw(g,0x8066);unsigned elapsed=(uint16_t)(now-last_tick);
 if(!tick_valid || elapsed>120) {elapsed=1;memset(shots,0,sizeof(shots));player_z=jump_velocity=0;}
 tick_valid=1;last_tick=now;
 bs_particles_tick(elapsed,rw(g,0xc8f6)==2 && rw(g,0x80c4),rw(g,0xc906));
 bs_step_motion((int16_t)rw(g,0x80c6),(int16_t)rw(g,0x80c8),player_z<=0 && !jump_request,slow_walk,crouch,rw(g,0xc906),rw(g,0xc8f6)==2 && rw(g,0x80c4));
 if(rw(g,0xC8F6)!=2){pitch=0;jump_request=0;return;}
 bs_cheat_fill(g,0);if(bs_coop_host())bs_cheat_fill(g,1);
 bs_alert_enemies(g);
 if(!rw(g,0x80c4)){pitch=0;jump_request=0;return;}
 /* Widen the native projection itself so edge geometry and sprites agree.
    Keep the original fy/fx ratio and update all dependent wall constants. */
 if(getenv("BLOODSHOT_WIDE_CAMERA")) {
  ww(g,0x8400,64);ww(g,0x83FA,80);ww(g,0x83FC,10240);ww(g,0x83FE,10240);wl(g,0x8402,40960);
 }
 if(jump_request && player_z<=0){jump_velocity=3.2;}
 jump_request=0;
 for(unsigned i=0;i<elapsed && i<6;i++) {
  if(player_z>0 || jump_velocity>0) {player_z+=jump_velocity;jump_velocity-=0.18;
   if(player_z<=0){player_z=0;jump_velocity=0;}}
 }
 if(weapon_request>=0){select_weapon(g,weapon_request);weapon_request=-1;}
 if(wheel_request) {
  int owned[19]={0},count=1,current=0;uint32_t p=rl(g,0x81BC);
  int id=p?(int)rw(g,p):0;
  for(int w=1;w<=18;w++)for(unsigned a=0x812C;a<=0x81B4;a+=8)if(rw(g,a)==w){owned[count++]=w;break;}
  for(int i=0;i<count;i++)if(owned[i]==id)current=i;
  int n=(current+wheel_request)%count;if(n<0)n+=count;
  select_weapon(g,owned[n]);wheel_request=0;
 }
}
#include "bloodshot_animation.h"
void bloodshot_event(m68k_context *ctx,int event) {
 if(!bloodshot_enabled())return;
 genesis_context *g=ctx->system;uint32_t a=ctx->aregs[0]&0xFFFFFF;
 shot_state *s=&shots[(a&65535)/2];
 static uint16_t test_ram[32768];static uint8_t test_pickups[512];
 if(event==28 && getenv("BLOODSHOT_TEST_NET")){memcpy(test_ram,g->work_ram,sizeof(test_ram));memcpy(test_pickups,bs_pickups,512);return;}
 if(event==27 && getenv("BLOODSHOT_TEST_NET")){
  unsigned types[]={40,41,42,43,44,45,29,30,31,32,33,34,35,36,37,38};
  for(unsigned i=0;i<16;i++){unsigned a=rw(g,0x7d00+i*4),b=rw(g,0x7d02+i*4);fprintf(stderr,"Pickup result %u: first=%u second=%u\n",types[i],a,b);if(a!=types[i] || b)exit(85);}
  if(rw(g,0x7d70)!=1 || rw(g,0x7d72) || rw(g,0x7d74) || rw(g,0x7d76)!=1)exit(86);
  fprintf(stderr,"PASS native pickups: 16 types independently collected; repeat blocked; keycards isolated\n");
  memcpy(g->work_ram,test_ram,sizeof(test_ram));memcpy(bs_pickups,test_pickups,512);return;
 }
 if(event==29 && bs_coop_host()){
  unsigned player=ctx->aregs[6];if(player==0xffff80c4 || player==0xffff8234){ww(g,player+0xfe,1);bs_eliminated|=player==0xffff80c4?1:2;}return;
 }
 if(event==30 && bs_coop_host()){
  for(unsigned i=0;i<2;i++)if(bs_eliminated&(1u<<i)){
   unsigned p=i?0x8234:0x80c4;memset(g->work_ram+p/2,0,0x170);ww(g,p,1);ww(g,p+0xfe,1);ww(g,p+0x100,1);wl(g,p+0x136,0x3611a);
   fprintf(stderr,"Coop next-level respawn player=%u lives=1 weapon=default\n",i+1);
  }
  bs_eliminated=0;player_z=jump_velocity=remote_z=remote_jump=0;crouch=remote_crouch=0;return;
 }
 if(event==25 && bs_coop_host()){ctx->dregs[0]=bs_pickup_begin(g,ctx->aregs[0]&0xffffff,ctx->aregs[6]);return;}
 if(event==26 && bs_coop_host()){bs_pickup_end(g);return;}
 if(event==24 && bs_coop_host()){if(ctx->dregs[0])ctx->dregs[0]=1;return;}
 if(event==20 && bs_coop_host()){bs_remote_input(g);return;}
 if(event==22 && bs_coop_host() && ctx->aregs[6]==0xffff8234){
  static uint32_t presses[6];bs_net_input in;bs_net_input_get(&in);unsigned held=0xffffffff,edge=0xffffffff;
  static const unsigned bits[6]={0,1,2,3,4,6};
  for(unsigned i=0;i<6;i++){if(in.held&(1u<<i))held&=~(1u<<bits[i]);if(in.press[i]!=presses[i])edge&=~(1u<<bits[i]);presses[i]=in.press[i];}
  wl(g,0x838a,held);wl(g,0x838e,edge);return;
 }
 if(event==23 && bs_coop_host()){
  memset(bs_pickups,0,sizeof(bs_pickups));memset(bs_pickup_signature,0,sizeof(bs_pickup_signature));
  /* Both players start the cooperative level at the campaign spawn. */
  ww(g,0x8236,rw(g,0x80c6));ww(g,0x8238,rw(g,0x80c8));ww(g,0x823a,rw(g,0x80ca));
  for(unsigned off=10;off<=18;off+=2)ww(g,0x8234+off,rw(g,0x80c4+off));
  remote_z=remote_jump=0;remote_pitch=0;return;
 }
 if(event==1 && a>=0xFF0000) {
  s->active=0;s->wall_blast=0;grenade_gravity_remainder[(a&65535)/2]=0;
  unsigned owner=rl(g,a+0x1e);int second=bs_coop_host() && owner==0xffff8234;
  if(owner!=0xFFFF80C4 && !second)return;
  double vx=(int16_t)rw(g,a+0x16),vy=(int16_t)rw(g,a+0x18),speed=hypot(vx,vy);
  double angle=(second?remote_pitch:pitch)*(6.283185307179586/16384.0);
  if(second)remote_shots++;else shot_serial++;
  unsigned inv=rl(g,second?0x832c:0x81bc);s->weapon=inv?rw(g,inv):0;
  s->active=1;s->owner=rl(g,a+0x1e);s->z=(rw(g,a)==0x1B?(int16_t)rw(g,a+12):0)-(second?remote_z-(remote_crouch?32:0):eye());s->dz=sin(angle)*speed;
  /* Slot 8 travels 30% farther over the same native ballistic flight time. */
  double range_scale=s->weapon==7?1.3:1.0;
  ww(g,a+0x16,(int)lround(vx*cos(angle)*range_scale));ww(g,a+0x18,(int)lround(vy*cos(angle)*range_scale));
  s->trail_x=(int16_t)rw(g,a+14);s->trail_y=(int16_t)rw(g,a+16);s->trail_z=s->z;
  if(getenv("BLOODSHOT_TRAIL_DEBUG"))fprintf(stderr,"Projectile spawn weapon=%u vx=%.0f vy=%.0f scaled=%d,%d\n",s->weapon,vx,vy,(int16_t)rw(g,a+22),(int16_t)rw(g,a+24));
  ww(g,a+0x0c,(int)lround(s->z));
 } else if(event==14) {
  bs_wall_impact(g,ctx,a,s->weapon);
 } else if(event==13) {
  int v=rw(g,0xBAB4)==2;unsigned wall=rl(g,0x80B4);
  if(scene_wall_count[v]<512)scene_walls[v][scene_wall_count[v]++]=wall;
  wall_span *span=&wall_spans[v][(wall&65535)/2];
  int length=(ctx->dregs[2]&65535)+1;
  *span=(wall_span){wall,(int16_t)ctx->dregs[0]/10,length,
   ctx->dregs[4]/8388608.0f,ctx->dregs[4]/8388608.0f+(int32_t)ctx->dregs[5]/8388608.0f*length,
   ctx->dregs[6]&65535,(ctx->dregs[6]&65535)+(int32_t)ctx->dregs[7]/65536.0f*length};
 } else if(event==10) {
  int v=(rw(g,0xBAB4)==2);unsigned table=rl(g,0x8D2C)&65535;
  if(table+2240>65536)return;
  for(int x=0;x<224;x++) {
   unsigned off=table+x*10;views[v][x].h=rw(g,off);uint32_t tex=rl(g,off+6);
   uint32_t wallptr=rl(g,off+2);views[v][x].wall=wallptr;
   uint32_t base=((uint32_t)mw(g,wallptr)<<16)|mw(g,wallptr+2);
   base&=0x7FFFFFFF;
   views[v][x].material=base;views[v][x].u=((tex&0x7FFFFFFF)-base)/128.0f;
   wall_span *span=&wall_spans[v][(wallptr&65535)/2];
   if(span->wall==wallptr && span->length>0 && x>=span->start && x<span->start+span->length) {
    float f=(float)(x-span->start)/span->length,h=span->h0+(span->h1-span->h0)*f;
    if(h>0)views[v][x].u=((1-f)*span->u0*span->h0+f*span->u1*span->h1)/h;
   }
   for(int i=0;i<64;i++)views[v][x].tex[i]=mb(g,tex+i);
  }
  view_valid[v]=1;view_eye[v]=eye();view_slope[v]=slope()*rw(g,0x83FA)/100.0;
  view_px[v]=(int16_t)rw(g,0x80C6);view_py[v]=(int16_t)rw(g,0x80C8);
  float angle=rw(g,0x80CA)/64.0f+64;unsigned ai=(unsigned)angle&255;float af=angle-floorf(angle);
  view_sin[v]=((1-af)*(int16_t)mw(g,0x758+ai*2)+af*(int16_t)mw(g,0x758+((ai+1)&255)*2))/16384.0f;
  view_cos[v]=((1-af)*(int16_t)mw(g,0x958+ai*2)+af*(int16_t)mw(g,0x958+((ai+1)&255)*2))/16384.0f;
  static int materials_logged;
  if(getenv("BLOODSHOT_MATERIAL_DEBUG") && !materials_logged++)for(int x=0;x<224;x++)if(!x || views[v][x].material!=views[v][x-1].material)fprintf(stderr,"Material x=%d base=%08x wall=%08x u=%.1f\n",x,views[v][x].material,views[v][x].wall,views[v][x].u);
  static int references_saved;
  const char *refs=getenv("BLOODSHOT_TEXTURE_REFERENCE");
  if(refs && !references_saved) {
   references_saved=1;
   unsigned bases[]={0x0a1822,0x0a5822,0x0a9822,0x0ad822,0x0ae822,0x0af822,0x0b3822,0x0b7822,0x0bb822,0x0bf822,0x0c3822,0x0cb822,0x0cf822,0x0d3822,0x0d7822,0x0db822,0x0df822,0x0e3822,0x0e7822,0x0e8822,0x0e9822,0x0ed822,0x0f1822,0x0f3822,0x0f5822,0x0f9822,0x0fd822};int widths[]={128,128,128,32,32,128,128,128,128,128,128,128,128,128,128,128,128,128,32,32,128,128,64,64,128,128,128};
   for(unsigned k=0;k<sizeof(bases)/sizeof(*bases);k++) {
    SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormat(0,widths[k],128,32,SDL_PIXELFORMAT_ARGB8888);
    for(int yy=0;yy<128;yy++)for(int xx=0;xx<widths[k];xx++) {
     unsigned sample=yy<64?63-yy:yy-64;
     unsigned index=mb(g,bases[k]+xx*128+sample)>>4;
     ((pixel_t *)((uint8_t *)surface->pixels+yy*surface->pitch))[xx]=g->vdp->colors[index+(yy<64?0:16)];
    }
    char filename[2048];snprintf(filename,sizeof(filename),"%s/%06x.bmp",refs,bases[k]);SDL_SaveBMP(surface,filename);SDL_FreeSurface(surface);
   }
  }
 } else if(event==12) {
  entity_count[rw(g,0xBAB4)==2]=0;
  scene_wall_count[rw(g,0xBAB4)==2]=0;
 } else if(event==11) {
  if(rl(g,0x8418)!=0xFFFF80C4)return;
  int v=(rw(g,0xBAB4)==2),depth=(int16_t)ctx->dregs[1];
  uint32_t sp=rl(g,a+2);int w=mw(g,sp),h=mw(g,sp+2);
  if(depth<=0 || w<=0 || h<=0 || w>256 || h>256 || entity_count[v]>=256)return;
  uint32_t tex=((uint32_t)mw(g,sp+8)<<16)|mw(g,sp+10);
  entity_view *o=&entities[v][entity_count[v]++];
  *o=(entity_view){tex&0x7FFFFFFF,w,h,(tex>>31)!=0,(int16_t)mw(g,sp+4),(int16_t)mw(g,sp+6),
       (int16_t)rw(g,a+12),(int16_t)ctx->dregs[2],depth,rw(g,0x8400),rw(g,0x83FA),rl(g,0x8402)/depth};
  o->object=a;o->world_x=(int16_t)rw(g,a+14);o->world_y=(int16_t)rw(g,a+16);
  if(rw(g,a)==0x30 && shots[(a&65535)/2].wall_blast)o->pivot_y=h/2;
  o->sprite_scale=1;
  bs_animation(g,o);
 }
}
uint16_t bloodshot_query(m68k_context *ctx,unsigned port) {
 genesis_context *g=ctx->system;uint32_t a=ctx->aregs[0]&0xFFFFFF;
 shot_state *s=&shots[(a&65535)/2];
 if(port==0xA130D6)return bs_coop_host() && bs_net_friendly_fire();
 if(port==0xA130D8)return bs_coop_host();
 if(port==0xA130DA) {
  unsigned target=ctx->aregs[6];if((target==0xffff80c4 && (bs_cheats[0]&1)) || (target==0xffff8234 && bs_coop_host() && (bs_cheats[1]&1)))return 0;
  unsigned damage=ctx->dregs[0]&65535,owner=rl(g,a+0x1e);
  /* Player-owned shots retain normal damage, including against teammates. */
  /* Ownership survives death: an enemy missile still hurts after its shooter dies.
     Player-owned blasts and unowned hazards keep their native damage. */
  if(a>=0xff0000 && owner>=0xffff0000 && owner<0xffff2d24 && !(owner&1)) {
   unsigned profile=rl(g,owner+0x16);
   if(profile>=0x63be && profile<0x680c && !((profile-0x63be)%58))damage=damage>16383?32767:damage*2;
  }
  return damage;
 }
 if(port==0xA130DC) {
  int cannon=a>=0xFF0000 && rw(g,a)==0x18 && (rl(g,a+0x1e)==0xFFFF80C4 || (bs_coop_host() && rl(g,a+0x1e)==0xffff8234)) && s->active && s->weapon==3;
  if(cannon){
   float x,y,z;bs_wall_contact(g,ctx,a,&x,&y,&z);
   ww(g,a+14,(int)lroundf(x));ww(g,a+16,(int)lroundf(y));ww(g,a+12,(int)lroundf(z));
   s->active=0;s->wall_blast=1;if(getenv("BLOODSHOT_IMPACT_DEBUG"))fprintf(stderr,"Cannon native mine blast object=%x\n",a);}
  return cannon;
 }
 if(port==0xA130E6){
  int speed=(int16_t)ctx->dregs[6],original=speed;
  if(ctx->aregs[6]==0xFFFF80C4 || (bs_coop_host() && ctx->aregs[6]==0xffff8234)){
   if(ctx->aregs[6]==0xffff8234?(remote_crouch || remote_slow):(crouch || slow_walk))speed=(int)floor(speed*.5);
   speed=(int)lround(speed*.8);
  }
  if(getenv("BLOODSHOT_SPEED_DEBUG"))fprintf(stderr,"Player speed original=%d scaled=%d slow=%d crouch=%d player=%d\n",original,speed,slow_walk,crouch,ctx->aregs[6]==0xFFFF80C4);
  return (uint16_t)speed;
 }
 if(port==0xA130E4) {
  if(bs_coop_host() && net_sound_count<64)net_sounds[net_sound_count++]=ctx->dregs[0]&65535;
  if(getenv("BLOODSHOT_SOUND_DEBUG"))fprintf(stderr,"SFX id=%d tick=%u\n",(int16_t)ctx->dregs[0],rw(g,0x8066));
  static int recorded;const char *record=getenv("BLOODSHOT_DOOR_RECORD");
  if(record && getenv("BLOODSHOT_CAPTURE_ISOLATED") && rw(g,0x7ffa)!=1)return 1;
  if(record && (uint16_t)ctx->dregs[0]==(getenv("BLOODSHOT_RECORD_ID")?atoi(getenv("BLOODSHOT_RECORD_ID")):27) && !recorded++)render_save_audio(strdup(record));
  if(record && getenv("BLOODSHOT_CAPTURE_SILENT"))return 1;
  unsigned mode=rw(g,0x6b04);
  if(!record && (mode==1 || mode==2) && bs_play_sfx((uint16_t)ctx->dregs[0]))return 1;
  return 0;
 }
 if(port==0xA130E2) {
  unsigned type=rw(g,a);
  if(a<0xFF0000 || (rl(g,a+0x1e)!=0xFFFF80C4 && !(bs_coop_host() && rl(g,a+0x1e)==0xffff8234)) || type<0x18 || type>0x1c || type==0x1a)return 0;
  double x=(int16_t)rw(g,a+14),y=(int16_t)rw(g,a+16);
  double dx=(int16_t)rw(g,0x80b4),dy=(int16_t)rw(g,0x80b8),length=dx*dx+dy*dy;
  int z=(int16_t)rw(g,a+12);unsigned hit=0,end=rl(g,0xc140)&65535;double nearest=2;
  if(end>0x6000)return 0;
  /* Native wall rejection precedes this query. Sweep to avoid skipping small mines. */
  for(unsigned m=0;m<=end;m+=54) {
   unsigned mt=rw(g,m);if(mt!=0x1a && mt!=0x2e)continue;
   unsigned sp=rl(g,m+2)&0x7fffffff;
   int h=mw(g,sp+2),pivot=(int16_t)mw(g,sp+6),base=(int16_t)rw(g,m+12);
   if(h<=0 || h>256 || z<base-2*pivot-2 || z>base+2*(h-pivot)+2)continue;
   double mx=(int16_t)rw(g,m+14)-x,my=(int16_t)rw(g,m+16)-y;
   double t=length?(mx*dx+my*dy)/length:0;if(t<0)t=0;if(t>1)t=1;
   double ex=mx-dx*t,ey=my-dy*t;
   if(ex*ex+ey*ey<=32*32 && t<nearest){nearest=t;hit=0xff0000|m;}
  }
  if(!hit)return 0;
  /* Same script, timer and type as native mine detonation; native blast damage follows. */
  ww(g,hit,0x30);wl(g,hit+2,((uint32_t)mw(g,0x6a24)<<16)|mw(g,0x6a26));
  wl(g,hit+6,0x6a24);ww(g,hit+10,6);s->active=0;
  if(getenv("BLOODSHOT_MINE_DEBUG"))fprintf(stderr,"Mine shot=%x mine=%x z=%d exploded\n",a,hit,z);
  return 1;
 }
 if(port==0xA130E0) {
  unsigned ticks=rw(g,0x806A);if(ticks>6)ticks=6;
  unsigned total=3*ticks+grenade_gravity_remainder[(a&65535)/2];
  grenade_gravity_remainder[(a&65535)/2]=total&3;
  if(getenv("BLOODSHOT_GRENADE_DEBUG"))fprintf(stderr,"Grenade a=%x ticks=%u z=%d vz=%d gravity=%u\n",a,ticks,(int16_t)rw(g,a+12),(int16_t)rw(g,a+40),total/4);
  return total/4;
 }
 if(port==0xA130F2)return ctx->aregs[6]==0xffff8234 && bs_coop_host()?(remote_crouch || remote_slow):(ctx->aregs[6]==0xFFFF80C4) && (crouch || slow_walk);
 if(port==0xA130FA){unsigned who=bs_coop_host() && ctx->aregs[6]==0xffff8234;int keys=bs_keys_dirty[who]?4:0;bs_keys_dirty[who]=0;int welcome=bs_welcome_pending?2:0;if(welcome)bs_welcome_pending--;if(bs_coop_host() && ctx->aregs[6]==0xffff8234){int dirty=remote_dirty;remote_dirty=0;return dirty|welcome|keys;}int dirty=weapon_dirty;weapon_dirty=0;return dirty|welcome|keys;}
 if(port==0xA130FC)return (uint16_t)pitch;
 if(port==0xA130FE)return (int16_t)lround(eye()*256);
 if(!bloodshot_enabled())return 1;
 if(port==0xA130F4) {
  if(!s->active || rl(g,a+0x1e)!=s->owner)return 1;
  unsigned ticks=rw(g,0x806A);if(ticks>6)ticks=6;
  /* Keep native grenade gravity, while adding the launch pitch component. */
  s->z=(int16_t)rw(g,a+0xc)+(s->z-round(s->z))+s->dz*ticks;
  ww(g,a+0xc,(int)lround(s->z));
  if(s->weapon==3 || s->weapon==7)bs_projectile_trail(g,a,s);
  /* Grenades retain native clamping and floor/contact detonation. */
  if(rw(g,a)==0x1B)return 1;
  if(s->z< -128 || s->z>128){s->active=0;return 0;}return 1;
 }
 if(port==0xA130F6) {
  if(!s->active || (rl(g,a+0x1e)!=0xFFFF80C4 && !(bs_coop_host() && rl(g,a+0x1e)==0xffff8234)))return 1;
  uint32_t target=ctx->aregs[1];uint32_t sprite=rl(g,target+2);
  int z=(int16_t)rw(g,a+0xc),base=(int16_t)rw(g,target+0xc);
  int h=mw(g,sprite+2),pivot=(int16_t)mw(g,sprite+6);
  if(h<=0 || h>512)return 0;
  int top=base-2*pivot,bottom=top+2*h;
  return z>=top-2 && z<=bottom+2;
 }
 if(port==0xA130F8) {
  int z=(int16_t)rw(g,a+0xc);
  int second=bs_coop_host() && ctx->aregs[6]==0xffff8234;double h=second?remote_z:player_z;int low=second?remote_crouch:crouch;
  return z>=(-96+(low?64:0)-h) && z<=(128-h);
 }
 return 0;
}
/* The fixed HUD/message plane is independent of the world and sprites.
   Reapply its nontransparent pixels last, including transient game messages. */
static pixel_t ui_overlay[256*240];
static pixel_t hud_plane[256*240],menu_planes[256*240];
static uint16_t vram_word(vdp_context *v,unsigned a) {return (v->vdpmem[a&65535]<<8)|v->vdpmem[(a+1)&65535];}
/* Read tile planes independently of the native sprite compositor. Large world
   sprites can cross its HUD clipping rectangle with the extended camera. */
/* HUD patterns are immutable ROM art. Level texture DMA can reuse their
   VRAM allocation; retain live tilemap selection/flips, but not recycled pixels. */
static unsigned bs_hud_pattern(genesis_context *g,unsigned tile,unsigned offset) {
 unsigned base=rw(g,0x8d0e),relative=(tile-base)&2047;
 if(base && relative<0xeb)return mb(g,0x104e72+relative*32+offset);
 return g->vdp->vdpmem[(tile*32+offset)&65535];
}
static pixel_t bs_plane_pixel(genesis_context *g,int plane,int x,int y,unsigned *priority,int stable_hud) {
 vdp_context *v=g->vdp;*priority=0;
 x-=BORDER_LEFT;y-=v->border_top;if(x<0 || y<0 || y>=224)return 0;
 unsigned table=plane?(v->regs[REG_SCROLL_B]&7)<<13:(v->regs[REG_SCROLL_A]&56)<<10;
 unsigned hs=(v->regs[REG_HSCROLL]<<10)+2*plane,mode=v->regs[11]&3;
 if(mode==2)hs+=(y&~7)*4;else if(mode==3)hs+=y*4;
 int cols=(v->regs[REG_SCROLL]&3)==1?64:(v->regs[REG_SCROLL]&3)==3?128:32;
 int rows=((v->regs[REG_SCROLL]>>4)&3)==1?64:((v->regs[REG_SCROLL]>>4)&3)==3?128:32;
 int sx=(x-vram_word(v,hs))&(cols*8-1),sy=(y+v->vsram[plane])&(rows*8-1);
 unsigned entry=vram_word(v,table+2*((sy/8)*cols+sx/8));*priority=entry>>15;
 int tx=sx&7,ty=sy&7;if(entry&0x800)tx=7-tx;if(entry&0x1000)ty=7-ty;
 unsigned b=stable_hud?bs_hud_pattern(g,entry&2047,ty*4+tx/2):v->vdpmem[((entry&2047)*32+ty*4+tx/2)&65535],index=tx&1?b&15:b>>4;
 return index?g->vdp->colors[((entry>>9)&48)+index]|0xff000000:0;
}
static void bs_capture_planes(genesis_context *g,int menus) {
 /* The co-op HUD draws its own inventory, map and ammo. The health tube
    in hd_blue_gauge is the only panel sampled from this plane. */
 int tube=!menus && bs_net_status()==2 && getenv("BLOODSHOT_BLUE_GAUGE");
 for(int y=tube?72:0;y<(tube?235:240);y++)for(int x=tube?22:0;x<(tube?34:256);x++) {
  unsigned pa,pb;pixel_t b=bs_plane_pixel(g,1,x,y,&pb,!menus);
  hud_plane[y*256+x]=b?b:0xff000000;
  if(menus){pixel_t a=bs_plane_pixel(g,0,x,y,&pa,0);
   menu_planes[y*256+x]=(b && pb && !pa)?b:a?a:b?b:g->vdp->colors[g->vdp->regs[7]&63]|0xff000000;
  }
 }
}
static void bloodshot_capture_ui(genesis_context *g) {
 vdp_context *v=g->vdp;unsigned table=(v->regs[REG_SCROLL_B]&7)<<13;
 unsigned scrollbase=v->regs[REG_HSCROLL]<<10;
 int scrollx=vram_word(v,scrollbase+2),scrolly=v->vsram[1];
 int cells=(v->regs[REG_SCROLL]&3)==1?64:(v->regs[REG_SCROLL]&3)==3?128:32;
 for(int y=0;y<240;y++)for(int x=0;x<256;x++) {
  ui_overlay[y*256+x]=0;
  int sy=(y-v->border_top+scrolly)&255,sx=(x-BORDER_LEFT-scrollx)&(cells*8-1);
  if(x<BORDER_LEFT || y<v->border_top || y>=v->border_top+224)continue;
  unsigned entry=vram_word(v,table+2*((sy/8)*cells+sx/8));
  if((entry&2047)==((rw(g,0x8D0E)+0xE9)&2047) || (entry&2047)==((rw(g,0x8D0E)+0xEA)&2047))continue;
  if(!(entry&0x8000))continue; /* Low-priority B contains the old floor fill. */
  int tx=sx&7,ty=sy&7;if(entry&0x800)tx=7-tx;if(entry&0x1000)ty=7-ty;
  unsigned address=(entry&2047)*32+ty*4+tx/2;
  unsigned b=v->vdpmem[address&65535],index=tx&1?b&15:b>>4;
  if(index)ui_overlay[y*256+x]=g->vdp->colors[((entry>>9)&48)+index]|0xFF000000;
 }
 static int dumped;
 const char *dump=getenv("BLOODSHOT_UI_DUMP");
 if(dump && !dumped++) {
  SDL_Surface *surface=SDL_CreateRGBSurfaceWithFormatFrom(ui_overlay,256,240,32,256*sizeof(pixel_t),SDL_PIXELFORMAT_ARGB8888);
  if(surface){SDL_SaveBMP(surface,dump);SDL_FreeSurface(surface);}
 }
}
static int entity_far_first(const void *a,const void *b) {
 return ((const entity_view *)b)->depth-((const entity_view *)a)->depth;
}
#include "bloodshot_directions.h"
void bloodshot_render(genesis_context *g,pixel_t *pixels,unsigned stride,unsigned width,unsigned height) {
 if(getenv("BLOODSHOT_NATIVE_PREVIEW"))return;
 if(!bloodshot_enabled() || width!=256 || height<240 || rw(g,0xC8F6)!=2)return;
 int v=(rw(g,0xBAB8)==2);if(!view_valid[v])return;
 double e=view_eye[v],t=view_slope[v];
 /* Off-axis vertical projection of the game's textured columns. The same
    slope defines projectile velocity; the separate sprite pass follows below. */
 for(int x=0;x<224;x++) {
  column *c=&views[v][x];double half=c->h/4.0;
  double horizon=160.0-200.0*t+half*e/128.0;
  for(int y=80;y<240;y++) {
   /* Preserve the fixed minimap overlay. */
   if(x+32>=205 && y<120)continue;
   double distance=fabs(y-horizon);unsigned sample=half>0?(unsigned)(distance*64/half):64;
   pixel_t color=render_map_color(0,0,y>=horizon?31:0);
   if(sample<64) {
    unsigned index=c->tex[sample]>>4; if(!index)index=c->tex[sample]&15;
    if(index)color=g->vdp->colors[index+(y<horizon?0:16)];
   }
   pixels[y*stride+x+32]=color;
  }
 }
 /* Bloodshot draws entities as VDP sprites, not wall textures. Reproject the
    original column-major sprite art before native clipping discards its rows. */
 qsort(entities[v],entity_count[v],sizeof(entity_view),entity_far_first);
 for(unsigned i=0;i<entity_count[v];i++) {
  entity_view *o=&entities[v][i];
  double sx=2.0*o->fx/o->depth,sy=2.0*o->fy/o->depth;
  double left=144.0+o->center_x-o->pivot_x*sx;
  double top=160.0-200.0*t+(o->z+e)*o->fy/o->depth-o->pivot_y*sy;
  int x0=(int)ceil(left),x1=(int)ceil(left+o->width*sx);
  int y0=(int)ceil(top),y1=(int)ceil(top+o->height*sy);
  if(x0<32)x0=32;if(x1>256)x1=256;if(y0<80)y0=80;if(y1>240)y1=240;
  for(int x=x0;x<x1;x++) {
   if(o->wall_height<=(int)views[v][x-32].h)continue;
   int tx=(int)((x-left)/sx);if(tx<0 || tx>=o->width)continue;
   if(o->flip)tx=o->width-1-tx;
   for(int y=y0;y<y1;y++) {
    if(x>=205 && y<120)continue;
    int ty=(int)((y-top)/sy);if(ty<0 || ty>=o->height)continue;
    unsigned index=mb(g,o->texture+tx*o->height+ty)&15;
    if(index)pixels[y*stride+x]=g->vdp->colors[32+index];
   }
  }
 }
 bloodshot_capture_ui(g);
 for(int y=80;y<240;y++)for(int x=32;x<256;x++)if(ui_overlay[y*256+x])pixels[y*stride+x]=ui_overlay[y*256+x];

}

/* Output-resolution rasterization with optional replacement materials.
   Horizontal geometry still comes from the original 224 wall rays. */
static pixel_t hd_mix(pixel_t a,pixel_t b,unsigned f) {
 unsigned inv=256-f;
 return 0xFF000000 | ((((a&0xFF00FF)*inv+(b&0xFF00FF)*f)>>8)&0xFF00FF)
  | ((((a&0x00FF00)*inv+(b&0x00FF00)*f)>>8)&0x00FF00);
}
static pixel_t hd_wall_sample(pixel_t colors[65],float sample) {
 if(sample<0)sample=0;if(sample>=64)return colors[64];
 int i=(int)sample;return hd_mix(colors[i],colors[i+1],(unsigned)((sample-i)*256));
}
typedef struct { int w,h; pixel_t *pixels; } hd_mip;
typedef struct { unsigned base; int source_width,count; hd_mip levels[16]; } hd_material;
static hd_material hd_materials[]={{.base=0x0a1822,.source_width=128},{.base=0x0a5822,.source_width=128},{.base=0x0a9822,.source_width=128},{.base=0x0ad822,.source_width=32},{.base=0x0ae822,.source_width=32},{.base=0x0af822,.source_width=128},{.base=0x0b3822,.source_width=128},{.base=0x0b7822,.source_width=128},{.base=0x0bb822,.source_width=128},{.base=0x0bf822,.source_width=128},{.base=0x0c3822,.source_width=128},{.base=0x0cb822,.source_width=128},{.base=0x0cf822,.source_width=128},{.base=0x0d3822,.source_width=128},{.base=0x0d7822,.source_width=128},{.base=0x0db822,.source_width=128},{.base=0x0df822,.source_width=128},{.base=0x0e3822,.source_width=128},{.base=0x0e7822,.source_width=32},{.base=0x0e8822,.source_width=32},{.base=0x0e9822,.source_width=128},{.base=0x0ed822,.source_width=128},{.base=0x0f1822,.source_width=64},{.base=0x0f3822,.source_width=64},{.base=0x0f5822,.source_width=128},{.base=0x0f9822,.source_width=128},{.base=0x0fd822,.source_width=128}};
static pixel_t hd_tint;
static void hd_load_materials(void) {
 static int loaded;if(loaded)return;loaded=1;
 const char *dir=getenv("BLOODSHOT_TEXTURE_PACK");if(!dir)return;
 for(unsigned i=0;i<sizeof(hd_materials)/sizeof(*hd_materials);i++) {
  hd_material *m=&hd_materials[i];char path[2048];snprintf(path,sizeof(path),"%s/%06x.bmp",dir,m->base==0xD7822?0xE3822:m->base==0xDB822?0xFD822:m->base);
  SDL_Surface *raw=SDL_LoadBMP(path);if(!raw){fprintf(stderr,"Texture unavailable: %s\n",path);continue;}
  SDL_Surface *s=SDL_ConvertSurfaceFormat(raw,SDL_PIXELFORMAT_ARGB8888,0);SDL_FreeSurface(raw);if(!s)continue;
  if(s->w>4096 || s->h>4096){SDL_FreeSurface(s);continue;}
  hd_mip *p=&m->levels[0];p->w=s->w;p->h=s->h;p->pixels=malloc(p->w*p->h*sizeof(pixel_t));
  if(!p->pixels){SDL_FreeSurface(s);continue;}
  for(int y=0;y<p->h;y++)memcpy(p->pixels+y*p->w,(uint8_t *)s->pixels+y*s->pitch,p->w*sizeof(pixel_t));
  SDL_FreeSurface(s);m->count=1;
  while((p->w>1 || p->h>1) && m->count<16) {
   hd_mip *n=&m->levels[m->count];n->w=p->w>1?p->w/2:1;n->h=p->h>1?p->h/2:1;
   n->pixels=malloc(n->w*n->h*sizeof(pixel_t));if(!n->pixels)break;
   for(int y=0;y<n->h;y++)for(int x=0;x<n->w;x++) {
    int x0=x*2,x1=x0+1<p->w?x0+1:x0,y0=y*2,y1=y0+1<p->h?y0+1:y0;
    n->pixels[y*n->w+x]=hd_mix(hd_mix(p->pixels[y0*p->w+x0],p->pixels[y0*p->w+x1],128),hd_mix(p->pixels[y1*p->w+x0],p->pixels[y1*p->w+x1],128),128);
   }m->count++;p=n;
  }
  fprintf(stderr,"HD texture %06x loaded: %dx%d, %d mip levels\n",m->base,m->levels[0].w,m->levels[0].h,m->count);
 }
}
static pixel_t hd_material_sample(hd_mip *p,int x0,int x1,unsigned wx,float v) {
 float y=v*p->h-0.5f;int iy=(int)floorf(y);unsigned wy=(unsigned)((y-iy)*256);
 int y0=iy<0?0:iy>=p->h?p->h-1:iy,y1=iy+1<0?0:iy+1>=p->h?p->h-1:iy+1;
 pixel_t c=hd_mix(hd_mix(p->pixels[y0*p->w+x0],p->pixels[y0*p->w+x1],wx),hd_mix(p->pixels[y1*p->w+x0],p->pixels[y1*p->w+x1],wx),wy);
 unsigned r=((c>>16)&255)*((hd_tint>>16)&255)/255,g=((c>>8)&255)*((hd_tint>>8)&255)/255,b=(c&255)*(hd_tint&255)/255;
 return 0xFF000000|(r<<16)|(g<<8)|b;
}
typedef struct {pixel_t *out;const pixel_t *native;unsigned stride;int start,end,game,v;float e,t;genesis_context *g;} hd_job;
static pixel_t hd_colors[224][2][65];
static float hd_depth[1920],hd_u[224];
static float hd_xs,hd_yzoom;
static int hd_left,hd_right,hd_world_left,hd_map_left,hd_modern,hd_world_top,hd_center_y;
static hd_job hd_jobs[8];
static SDL_sem *hd_start[8],*hd_done[8];
static int hd_workers;
static SDL_Thread *hd_threads[8];static SDL_atomic_t hd_stopping;
static void hd_shutdown(void){SDL_AtomicSet(&hd_stopping,1);for(int i=1;i<hd_workers;i++)SDL_SemPost(hd_start[i]);for(int i=1;i<hd_workers;i++){SDL_WaitThread(hd_threads[i],NULL);SDL_DestroySemaphore(hd_start[i]);SDL_DestroySemaphore(hd_done[i]);}hd_workers=0;}
#include "bloodshot_world.h"
#include "bloodshot_lighting.h"
#include "bloodshot_pixel.h"
#include "bloodshot_screen.h"
#include "bloodshot_viewmodel.h"
#include "bloodshot_world_models.h"
static void hd_draw_background(hd_job *job) {
 if(!job->game){bs_draw_screen(job);return;}
 pixel_t *out=job->out;const pixel_t *native=job->native;unsigned stride=job->stride;
 const float xs=hd_xs,ys=1080.0f/240;
 int v=job->v;float e=job->e,t=job->t;
 /* Filter the fixed HUD and non-game screens into the output layout. */
 for(int y=0;!(job->game && hd_modern) && y<1080;y++) {
  float fy=(y+0.5f)/ys-0.5f;if(fy<0)fy=0;
  int y0=(int)fy,y1=y0<239?y0+1:239;unsigned wy=(unsigned)((fy-y0)*256);
  for(int x=job->start;x<job->end;x++) {
   if(x<hd_left || x>=hd_right){out[y*1920+x]=0xFF000000;continue;}
   if(job->game && x>=hd_world_left && y>=360 && !(x>=hd_map_left && y<540))continue;
   float fx=(x-hd_left+0.5f)/xs-0.5f;if(fx<0)fx=0;
   int x0=(int)fx,x1=x0<255?x0+1:255;unsigned wx=(unsigned)((fx-x0)*256);
   out[y*1920+x]=hd_mix(hd_mix(native[y0*stride+x0],native[y0*stride+x1],wx),
      hd_mix(native[y1*stride+x0],native[y1*stride+x1],wx),wy);
  }
 }
 if(!job->game)return;
 for(int x=job->start>hd_world_left?job->start:hd_world_left;x<job->end && x<hd_right;x++) {
  bs_pixel_column(job,x);

 }
}
/* Native barrel blast animation: composite after solids, at the front of its
   3D volume. Projection and wall occlusion remain at the original blast origin. */
static int bs_barrel_blast(genesis_context *g,entity_view *o) {
 if(rw(g,o->object)!=48)return 0;
 unsigned sp=rl(g,o->object+2);
 return sp==0x1cc9fc || sp==0x1cd55a || sp==0x1ce46e || sp==0x1cf866 || sp==0x1d10d2 || sp==0x1d2bb2;
}
static void hd_draw_entities(hd_job *job) {
 if(!job->game)return;
 genesis_context *g=job->g;pixel_t *out=job->out;int v=job->v;
 float e=job->e,t=job->t,xs=hd_xs,ys=1080.0f/240;
 for(int effects=0;effects<2;effects++)for(unsigned i=0;i<entity_count[v];i++) {
  entity_view *o=&entities[v][i];int blast=bs_barrel_blast(g,o);
  if(blast!=effects)continue;
  if(bs_draw_world_model(job,i))continue;
  int beacon=hd_lighting && bs_alarm && rw(g,o->object)==23 && o->z<-100;
  float entity_red=0;
  if(hd_lighting && bs_alarm && !beacon)bs_illumination(o->world_x,o->world_y,o->z,0,0,-1,0,&entity_red);
  float dx=o->world_x-view_px[v],dy=o->world_y-view_py[v];
  float depth=(dy*view_sin[v]-dx*view_cos[v])*0.5f;
  if(depth<=0)continue;
  float sprite_iz=1.0f/fmaxf(4,depth-(blast?36.0f:0));
  float center=(dx*view_sin[v]+dy*view_cos[v])*o->fx/depth;
  float sx=2.0f*o->fx/depth*o->sprite_scale,sy=2.0f*o->fy/depth*o->sprite_scale;
  float left=hd_left+(144.0f+center-o->pivot_x*sx)*xs;
  float top=hd_center_y+(-200*t+(o->z+e)*o->fy/depth-o->pivot_y*sy)*hd_yzoom*ys;
  sx*=xs;sy*=ys*hd_yzoom;
  int x0=(int)floorf(left),x1=(int)ceilf(left+o->width*sx);
  int y0=(int)floorf(top),y1=(int)ceilf(top+o->height*sy);
  if(x0<hd_world_left)x0=hd_world_left;if(x1>hd_right)x1=hd_right;if(y0<hd_world_top)y0=hd_world_top;if(y1>1080)y1=1080;
  if(x0<job->start)x0=job->start;if(x1>job->end)x1=job->end;
  for(int x=x0;x<x1;x++) {
   if(rl(g,0x8402)/depth<=hd_depth[x])continue;
   float tx=(x+0.5f-left)/sx-0.5f;int ix=(int)floorf(tx);float fx=tx-ix;
   for(int y=y0;y<y1;y++) {
    if(!hd_modern && x>=hd_map_left && y<540)continue;
    if(sprite_iz<bs_world_depth[(y/2)*960+x/2])continue;
    float ty=(y+0.5f-top)/sy-0.5f;int iy=(int)floorf(ty);float fy=ty-iy;
    float red=0,green=0,blue=0,alpha=0;
    for(int dx=0;dx<2;dx++)for(int dy=0;dy<2;dy++) {
     int xx=ix+dx,yy=iy+dy;if(xx<0 || yy<0 || xx>=o->width || yy>=o->height)continue;
     unsigned index;
     if(o->mid)index=o->mid[xx*o->height+yy];
     else {if(o->flip)xx=o->width-1-xx;index=mb(g,o->texture+xx*o->height+yy)&15;}if(!index)continue;
     float w=(dx?fx:1-fx)*(dy?fy:1-fy);pixel_t color=g->vdp->colors[32+index];
     red+=((color>>16)&255)*w;green+=((color>>8)&255)*w;blue+=(color&255)*w;alpha+=w;
    }
    if(beacon && alpha>0){
     float phase=bs_alarm_phase+o->world_x*.003f+o->world_y*.002f;
     float highlight=fmaxf(0,1-fabsf((tx/o->width-.5f)*2-sinf(phase))*.9f);
     red=alpha*(150+105*highlight);green=alpha*(8+70*powf(highlight,8));blue=alpha*8;
    }else if(entity_red>0){red=fminf(255*alpha,red+(red*.7f+55*alpha)*entity_red);green=fminf(255*alpha,green+6*alpha*entity_red);}
    if(alpha>.5f)bs_world_depth[(y/2)*960+x/2]=sprite_iz;
    pixel_t old=out[y*1920+x];float remain=1-alpha;
    unsigned r=(unsigned)fminf(255,red+((old>>16)&255)*remain);
    unsigned gch=(unsigned)fminf(255,green+((old>>8)&255)*remain);
    unsigned bl=(unsigned)fminf(255,blue+(old&255)*remain);
    out[y*1920+x]=0xFF000000|(r<<16)|(gch<<8)|bl;
   }
  }
 }
}
static void bs_draw_particles(genesis_context *g,pixel_t *out,int v,float e,float t) {
 for(unsigned i=0;i<512;i++){
  bs_particle *p=&bs_particles[i];if(p->age>=p->life)continue;
  float dx=p->x-view_px[v],dy=p->y-view_py[v];float depth=(dy*view_sin[v]-dx*view_cos[v])*.5f;if(depth<4)continue;
  float sx=hd_left+(144+(dx*view_sin[v]+dy*view_cos[v])*rw(g,0x8400)/depth)*hd_xs;
  float sy=hd_center_y+(-200*t+(p->z+e)*rw(g,0x83fa)/depth)*hd_yzoom*4.5f;
  int size=(int)fminf(p->kind==3?40:p->kind==2?24:12,fmaxf(1,p->size*(p->kind>=2?1+p->age:1)*rw(g,0x8400)/depth*hd_xs));
  float alpha=(1-p->age/p->life)*(p->kind==3?.72f:p->kind==2?.28f:1);
  for(int yy=-size;yy<=size;yy++)for(int xx=-size;xx<=size;xx++){
   if(xx*xx+yy*yy>size*size)continue;int x=(int)sx+xx,y=(int)sy+yy;
   if(x<hd_world_left || x>=hd_right || y<hd_world_top || y>=1080)continue;
   if(rl(g,0x8402)/depth<=hd_depth[x])continue;
   pixel_t c=out[y*1920+x];unsigned r=(c>>16)&255,gr=(c>>8)&255,b=c&255;
   unsigned pr=p->color>>16,pg=(p->color>>8)&255,pb=p->color&255;
   if(p->kind>=2){float fade=alpha*(1-(float)(xx*xx+yy*yy)/(size*size+1));r=r*(1-fade)+pr*fade;gr=gr*(1-fade)+pg*fade;b=b*(1-fade)+pb*fade;}
   else{r=fminf(255,r+pr*alpha);gr=fminf(255,gr+pg*alpha);b=fminf(255,b+pb*alpha);}
   out[y*1920+x]=0xff000000|(r<<16)|(gr<<8)|b;
  }
 }
}
static int hd_light_phase;
static void hd_draw_scene(hd_job *job) {if(hd_light_phase){hd_light_grid(job);return;}hd_draw_background(job);hd_draw_entities(job);}
static int hd_worker(void *data) {
 int index=(int)(intptr_t)data;
 for(;;) {SDL_SemWait(hd_start[index]);if(SDL_AtomicGet(&hd_stopping))break;hd_draw_scene(&hd_jobs[index]);SDL_SemPost(hd_done[index]);}
 return 0;
}
/* Resample a native HUD rectangle without changing its physical aspect. */
static void hd_panel(pixel_t *out,const pixel_t *native,unsigned stride,int sx,int sy,int w,int h,int dx,int dy,float scale_x,float scale_y) {
 int dw=(int)(w*scale_x),dh=(int)(h*scale_y);
 for(int y=0;y<dh;y++)for(int x=0;x<dw;x++) {
  int xx=dx+x,yy=dy+y;if(xx<0 || xx>=1920 || yy<0 || yy>=1080)continue;
  float fx=(x+0.5f)/scale_x-0.5f,fy=(y+0.5f)/scale_y-0.5f;
  if(fx<0)fx=0;if(fy<0)fy=0;
  int x0=(int)fx,y0=(int)fy,x1=x0+1<w?x0+1:x0,y1=y0+1<h?y0+1:y0;
  unsigned wx=(unsigned)((fx-x0)*256),wy=(unsigned)((fy-y0)*256);
  out[yy*1920+xx]=hd_mix(hd_mix(native[(sy+y0)*stride+sx+x0],native[(sy+y0)*stride+sx+x1],wx),hd_mix(native[(sy+y1)*stride+sx+x0],native[(sy+y1)*stride+sx+x1],wx),wy);
 }
}
#include "bloodshot_hud.h"
#include "bloodshot_weapon.h"

/* During HD gameplay both PCs raycast the world locally. The native wall
   renderer constantly rewrites tiles that the guest never reads. Publish
   plane B (HUD and messages), its patterns, line scroll and the reticle.
   Menus and transitions still use the full VDP below. */
static void bs_game_vram(genesis_context *g,uint8_t *dest){
 vdp_context *v=g->vdp;
 unsigned table=(v->regs[REG_SCROLL_B]&7)<<13;
 unsigned scroll=(v->regs[REG_HSCROLL]&63)<<10;
 unsigned dims[4]={32,64,32,128};
 unsigned cols=dims[v->regs[REG_SCROLL]&3],rows=dims[(v->regs[REG_SCROLL]>>4)&3];
 /* The message plane uses a 256-pixel vertical wrap. */
 unsigned bytes=2*cols*rows;
 if(table+bytes>65536){memcpy(dest,v->vdpmem,65536);return;}
 memcpy(dest+table,v->vdpmem+table,bytes);
 memcpy(dest+scroll,v->vdpmem+scroll,1024);
 for(unsigned i=table;i<table+bytes;i+=2){
  unsigned pattern=(vram_word(v,i)&2047)*32;
  memcpy(dest+pattern,v->vdpmem+pattern,32);
 }
 unsigned cursor=rw(g,0x8d10);
 if(cursor)for(unsigned i=0;i<32;i++){
  unsigned pattern=((cursor+i)&2047)*32;
  memcpy(dest+pattern,v->vdpmem+pattern,32);
 }
}

void bloodshot_net_publish_frame(genesis_context *g,const pixel_t *native,unsigned stride){
 if(!bs_coop_host())return;static Uint32 last;Uint32 now=SDL_GetTicks();if(now-last<10)return;last=now;
 static bs_net_snapshot state;memcpy(state.ram,g->work_ram,sizeof(state.ram));
 if(rw(g,0xc8f6)==2)bs_game_vram(g,state.vram);
 else memcpy(state.vram,g->vdp->vdpmem,sizeof(state.vram));
 memcpy(state.regs,g->vdp->regs,sizeof(g->vdp->regs));memcpy(state.vsram,g->vdp->vsram,sizeof(state.vsram));memcpy(state.colors,g->vdp->colors,sizeof(state.colors));
 if(native && rw(g,0xc8f6)!=2)for(int y=0;y<240;y++)memcpy(state.native+y*256,native+y*stride,256*sizeof(pixel_t));else if(rw(g,0xc8f6)==2)memset(state.native,0,sizeof(state.native));
 if(getenv("BLOODSHOT_TEST_NET") && state.frame%30==0)fprintf(stderr,"Coop shots=%u p2input=%08x p2health=%u\n",remote_shots,rl(g,0x8382),rw(g,0x8338));
 state.ack_yaw=remote_previous.yaw;state.ack_pitch=remote_previous.pitch;
 state.player_jump[0]=player_z;state.player_jump[1]=remote_z;state.player_crouch[0]=crouch;state.player_crouch[1]=remote_crouch;
 for(unsigned i=0;i<2;i++){unsigned sel=rl(g,(i?0x8234:0x80c4)+0xf8);state.player_weapon[i]=sel?rw(g,sel):0;}
 state.team_dead=bloodshot_team_dead(g);state.host_pitch=pitch;state.host_eye=eye();state.pitch=remote_pitch;state.eye=remote_z-(remote_crouch?32:0);state.shots=remote_shots;state.frame++;
 memcpy(state.particles,bs_particles,sizeof(bs_particles));memcpy(state.pickups,bs_pickups,sizeof(bs_pickups));
 memcpy(state.cheats,bs_cheats,sizeof(bs_cheats));
 state.sound_count=net_sound_count;memcpy(state.sounds,net_sounds,net_sound_count*4);net_sound_count=0;bs_net_publish(&state);
}
static void bs_net_view(genesis_context *g,int v){
 /* The HD raycaster reads the whole level, independent of native split-screen culling. */
 int connected=bs_net_status()==2,local=!connected || bs_net_host();
 unsigned base=local?0x80c4:0x8234;
 if(!rw(g,base) && rw(g,base==0x80c4?0x8234:0x80c4)==1)base=base==0x80c4?0x8234:0x80c4;
 unsigned own=rl(g,base+0x40)&0xffffff;
 view_valid[v]=1;view_px[v]=(int16_t)rw(g,base+2);view_py[v]=(int16_t)rw(g,base+4);
 /* Native movement is integer-quantized and can update less often than presentation.
    A short bounded camera filter removes diagonal stair steps without extrapolating through walls. */
 static struct {float x,y;Uint32 time;unsigned base,level;int valid;} camera;
 Uint32 now_ms=SDL_GetTicks();float dt=(now_ms-camera.time)*.001f;
 float dx=view_px[v]-camera.x,dy=view_py[v]-camera.y;
 if(!camera.valid || camera.base!=base || camera.level!=rw(g,0xc906) || dt>.15f || dx*dx+dy*dy>96*96){camera.x=view_px[v];camera.y=view_py[v];}
 else if(dt>0){float blend=1-expf(-dt/.018f);camera.x+=dx*blend;camera.y+=dy*blend;}
 camera.valid=1;camera.base=base;camera.level=rw(g,0xc906);camera.time=now_ms;
 if(!getenv("BLOODSHOT_TEST_VIEW_EXACT")){view_px[v]=camera.x;view_py[v]=camera.y;}
 int predicted_yaw=0,predicted_pitch=0;
 if(rw(g,base)==1 && base==(local?0x80c4:0x8234)){
  if(local)predicted_yaw=bloodshot_pending_yaw();
  else if(!bs_net_host_paused()){bs_net_input local;bs_net_input_get(&local);predicted_yaw=(int32_t)((uint32_t)local.yaw-(uint32_t)bs_received_state.ack_yaw);predicted_pitch=(int32_t)((uint32_t)local.pitch-(uint32_t)bs_received_state.ack_pitch);}
 }
 float angle=((rw(g,base+6)+predicted_yaw)&16383)/64.0f+64;unsigned ai=(unsigned)angle&255;float af=angle-floorf(angle);
 view_sin[v]=((1-af)*(int16_t)mw(g,0x758+ai*2)+af*(int16_t)mw(g,0x758+((ai+1)&255)*2))/16384.0f;
 view_cos[v]=((1-af)*(int16_t)mw(g,0x958+ai*2)+af*(int16_t)mw(g,0x958+((ai+1)&255)*2))/16384.0f;
 view_eye[v]=base==0x80c4?(local?eye():bs_received_state.host_eye):(local?remote_z-(remote_crouch?32:0):bs_received_state.eye);
 int camera_pitch=base==0x80c4?(local?pitch:bs_received_state.host_pitch):(local?remote_pitch:bs_received_state.pitch);
 camera_pitch+=predicted_pitch;if(camera_pitch>2048)camera_pitch=2048;if(camera_pitch< -2048)camera_pitch=-2048;
 view_slope[v]=tanf(camera_pitch*6.28318530718f/16384)*.8f;
 if(!connected)return;
 entity_count[v]=0;unsigned end=rl(g,0xc140)&65535;if(end>0x6000)return;
 for(unsigned a=0;a<=end && entity_count[v]<256;a+=54){
  if((0xff0000|a)==own || !rw(g,a))continue;
  if(rw(g,a)>=29 && rw(g,a)<=45 && (bs_pickups[a/54]&(local?1:2)))continue;
  unsigned sp=rl(g,a+2)&0x7fffffff;if(sp>=0x200000 || sp<0x100000)continue;
  int w=mw(g,sp),h=mw(g,sp+2);if(w<=0 || h<=0 || w>256 || h>256)continue;
  float x=(int16_t)rw(g,a+14),y=(int16_t)rw(g,a+16),depth=((y-view_py[v])*view_sin[v]-(x-view_px[v])*view_cos[v])*.5f;if(depth<1)continue;
  unsigned tex=((unsigned)mw(g,sp+8)<<16)|mw(g,sp+10);if((tex&0x7fffffff)+(unsigned)w*h>=0x200000)continue;
  entity_view *o=&entities[v][entity_count[v]++];
  *o=(entity_view){tex&0x7fffffff,w,h,tex>>31,(int16_t)mw(g,sp+4),(int16_t)mw(g,sp+6),(int16_t)rw(g,a+12),0,(int)depth,64,80,40960/depth,0xff0000|a,x,y,NULL,1};
  bs_animation(g,o);
 }
 ww(g,0x8400,64);ww(g,0x83fa,80);wl(g,0x8402,40960);
}
int bloodshot_net_render_guest(genesis_context *g,pixel_t *out);
static unsigned bs_damage_flash(genesis_context *g,int alive,unsigned now_ms){
 static unsigned last_health,last_level,damage_until;static int damage_valid,was_hit;
 unsigned health=rw(g,0x81c8),level=rw(g,0xc906);int hit=rw(g,0x81da)!=0;
 if(!damage_valid || level!=last_level){damage_until=0;was_hit=hit;}
 else if((health<last_health && alive) || (hit && !was_hit && alive))damage_until=now_ms+360;
 last_health=health;last_level=level;damage_valid=1;was_hit=hit;
 int remaining=(int32_t)(damage_until-now_ms);unsigned strength=remaining>220?90:remaining>0?(unsigned)(90*remaining/220):0;
 return strength;
}
static int bs_render_hd_impl(genesis_context *g,pixel_t *out,const pixel_t *native,unsigned stride,unsigned width,unsigned height) {
 if(getenv("BLOODSHOT_NATIVE_PREVIEW"))return 0;
 if(!bloodshot_enabled() || !getenv("BLOODSHOT_HD") || width!=256 || height<240)return 0;
 uint64_t hd_time_start=SDL_GetPerformanceCounter();
 int wide=getenv("BLOODSHOT_WIDESCREEN")!=NULL;
 int v=bs_net_status()==2?0:rw(g,0xBAB8)==2;
 if(rw(g,0xc8f6)==2)bs_net_view(g,v);
 int game=rw(g,0xC8F6)==2 && view_valid[v];
 hd_modern=wide && game;
 if(!game){
  if(rw(g,0xC8F6)==3){bs_capture_planes(g,1);bs_prepare_screen(menu_planes,256);}
  else bs_prepare_screen(native,stride);
 }
 /* Render the world separately from HUD panels. The original projection has
    fx/fy=0.8; use the matching 1.25 pixel aspect for both axes and entities. */
 hd_xs=hd_modern?1920.0f/224:1440.0f/256;
 hd_left=hd_modern?-(int)(32*hd_xs):240;hd_right=hd_modern?1920:1680;
 hd_world_left=hd_modern?0:420;hd_map_left=1393;
 hd_world_top=hd_modern?0:360;hd_center_y=hd_modern?540:720;
 hd_yzoom=hd_modern?hd_xs/(1440.0f/256):1.0f;
 hd_tint=g->vdp->colors[11];
 if(game){bs_prepare_pixel_walls(g,v);bs_prepare_directions(g,v);}
 const float xs=hd_xs,ys=1080.0f/240;
 float e=view_eye[v],t=view_slope[v];
 /* U was captured before occlusion, then perspective-corrected. */
 for(int x=0;x<224;x++)hd_u[x]=views[v][x].u;
 for(int x=0;x<224;x++)for(int side=0;side<2;side++) {
  pixel_t bg=render_map_color(0,0,side?31:0);
  for(int k=0;k<64;k++) {unsigned index=views[v][x].tex[k]>>4;if(!index)index=views[v][x].tex[k]&15;
   hd_colors[x][side][k]=index?g->vdp->colors[index+16*side]:bg;
  }hd_colors[x][side][64]=bg;
 }
 if(!hd_workers) {
  atexit(hd_shutdown);
  hd_workers=SDL_GetCPUCount();if(hd_workers>8)hd_workers=8;if(hd_workers<1)hd_workers=1;
  for(int i=1;i<hd_workers;i++) {
   hd_start[i]=SDL_CreateSemaphore(0);hd_done[i]=SDL_CreateSemaphore(0);
   SDL_Thread *thread=SDL_CreateThread(hd_worker,"Bloodshot HD",(void *)(intptr_t)i);
   if(!thread) {SDL_DestroySemaphore(hd_start[i]);SDL_DestroySemaphore(hd_done[i]);hd_workers=i;break;}hd_threads[i]=thread;
  }
 }
 qsort(entities[v],entity_count[v],sizeof(entity_view),entity_far_first);
 bs_prepare_world_models(g,v,game);
 bs_alarm=rw(g,0xC9C6)!=0;
 bs_prepare_flash(g,v,game);
 hd_lighting=hd_modern && (bs_alarm || bs_flash_power>0) && getenv("BLOODSHOT_LIGHTING")!=NULL;
 if(hd_lighting)hd_prepare_lights(g,v);
 for(int i=0;i<hd_workers;i++) {
  hd_jobs[i]=(hd_job){out,native,stride,(1920*i/hd_workers)&~1,(1920*(i+1)/hd_workers)&~1,game,v,e,t,g};
 }
 if(hd_lighting) {
  hd_light_phase=1;
  for(int i=1;i<hd_workers;i++)SDL_SemPost(hd_start[i]);
  hd_draw_scene(&hd_jobs[0]);
  for(int i=1;i<hd_workers;i++)SDL_SemWait(hd_done[i]);
  hd_light_phase=0;
  if(getenv("BLOODSHOT_FLASH_DEBUG") && bs_flash_power>0){static unsigned logged=~0u;if(logged!=shot_serial){logged=shot_serial;float peak=0;for(int y=0;y<LIGHT_H;y++)for(int x=0;x<LIGHT_W;x++)peak=fmaxf(peak,bs_flashmap[y][x]);fprintf(stderr,"Muzzle light shot=%u peak=%.3f power=%.3f\n",shot_serial,peak,bs_flash_power);}}
 }
 for(int i=0;i<hd_workers;i++) {
  if(i)SDL_SemPost(hd_start[i]);
 }
 hd_draw_scene(&hd_jobs[0]);
 for(int i=1;i<hd_workers;i++)SDL_SemWait(hd_done[i]);
 uint64_t hd_time_background=SDL_GetPerformanceCounter();
 if(!game)return 1;
 bs_draw_particles(g,out,v,e,t);
 if(!hd_modern || bs_net_status()!=2 || !getenv("BLOODSHOT_BLUE_GAUGE") ||
    rw(g,0x8206) || rw(g,0xc904))bloodshot_capture_ui(g);
 static int scene_dumped;
 static int data_dumped,data_ready;
 const char *data_dump=getenv("BLOODSHOT_DATA_DUMP");
 if(data_dump && rw(g,0x8d0e) && ++data_ready>60 && !data_dumped++) {
  FILE *f=fopen(data_dump,"wb");if(f){fwrite(g->work_ram,1,65536,f);fwrite(g->vdp->vdpmem,1,65536,f);fwrite(g->vdp->colors,4,64,f);fwrite(g->vdp->regs,1,24,f);fclose(f);}
 }
 const char *scene_dump=getenv("BLOODSHOT_SCENE_DEBUG");
 if(scene_dump && !scene_dumped++) {
  SDL_Surface *s=SDL_CreateRGBSurfaceWithFormatFrom((void *)native,256,240,32,stride*sizeof(pixel_t),SDL_PIXELFORMAT_ARGB8888);
  SDL_SaveBMP(s,scene_dump);SDL_FreeSurface(s);
  fprintf(stderr,"Camera %d %d angle %d\n",(int16_t)rw(g,0x80C6),(int16_t)rw(g,0x80C8),rw(g,0x80CC));
  for(unsigned a=0;a<0x6000 && a<= (rl(g,0xC140)&65535);a+=54)if(rw(g,a))fprintf(stderr,"Object %04x type=%d sp=%08x x=%d y=%d z=%d\n",a,rw(g,a),rl(g,a+2),(int16_t)rw(g,a+14),(int16_t)rw(g,a+16),(int16_t)rw(g,a+12));
 }
 if(hd_modern) {
  bs_capture_planes(g,0);
  if(bs_net_status()==2 && rw(g,bs_net_host()?0x80c4:0x8234)!=1){}
  else if(bs_net_status()==2 && !bs_net_host()){
   uint16_t x=rw(g,0x80c6),y=rw(g,0x80c8);ww(g,0x80c6,rw(g,0x8236));ww(g,0x80c8,rw(g,0x8238));
   bs_held_weapon(g,out);ww(g,0x80c6,x);ww(g,0x80c8,y);
  }else bs_held_weapon(g,out);
  if(getenv("BLOODSHOT_BLUE_GAUGE"))hd_blue_gauge(g,out,hud_plane,256);
  else {
  /* Compact inventory/status panel, health column and minimap keep the same
     corrected pixel aspect as the original 4:3 display. */
  hd_panel(out,native,stride,13,11,243,61,504,877,3.75f,3.0f);
  pixel_t health[163*19];
  for(int y=0;y<19;y++)for(int x=0;x<163;x++)health[y*163+x]=native[(72+162-x)*stride+13+y];
  hd_panel(out,health,163,0,0,163,19,756,807,2.5f,3.125f);
  hd_panel(out,ui_overlay,256,205,73,49,41,1435,937,3.75f,3.0f);
  }
  /* Native transient messages are independent of the relocated HUD. */
  for(int y=120;(rw(g,0x8206) || rw(g,0xc904)) && y<240;y++)for(int x=40;x<256;x++) {
   pixel_t c=ui_overlay[y*256+x];if(!c)continue;
   int x0=(int)(960+(x-144)*5.0f),x1=(int)(960+(x+1-144)*5.0f);
   int y0=540+(y-160)*4,y1=y0+4;
   for(int yy=y0;yy<y1 && yy<1080;yy++)for(int xx=x0;xx<x1 && xx<1920;xx++)if(xx>=0 && yy>=0)out[yy*1920+xx]=c;
  }
 } else {
  for(int y=360;y<1080;y++)for(int x=hd_world_left;x<hd_right;x++) {
   int nx=(int)((x-hd_left+0.5f)/xs),ny=(int)((y+0.5f)/ys);
   pixel_t color=ui_overlay[ny*256+nx];if(color)out[y*1920+x]=color;
  }
 }
 /* A small output-resolution crosshair, not a magnified low-resolution one. */
 uint32_t weapon=rl(g,0x81BC);int native_reticle=weapon && rw(g,weapon)==2;
 int alive=bs_net_status()!=2 || rw(g,bs_net_host()?0x80c4:0x8234)==1;
 if(native_reticle && alive)bs_native_reticle(g,out);
 if(alive && !native_reticle && getenv("BLOODSHOT_CROSSHAIR"))for(int dy=-7;dy<=7;dy++)for(int dx=-7;dx<=7;dx++) {
  int line=(abs(dx)<=1 && abs(dy)<=5)||(abs(dy)<=1 && abs(dx)<=5);
  int border=(abs(dx)<=2 && abs(dy)<=7)||(abs(dy)<=2 && abs(dx)<=7);
  if(border)out[(hd_center_y+dy)*1920+(hd_modern?960:hd_left+(int)(144*xs))+dx]=line?0xFFFFFFFF:0xFF000000;
 }
 unsigned strength=bs_damage_flash(g,alive,SDL_GetTicks());
 if(strength)for(int i=0;i<1920*1080;i++)out[i]=hd_mix(out[i],0xffff1010,strength);
 if(getenv("BLOODSHOT_HD_PROFILE")) {
  static double background_ms,entity_ms;static unsigned count;static uint64_t first;
  if(!count)first=hd_time_start;
  double factor=1000.0/SDL_GetPerformanceFrequency();
  background_ms+=(hd_time_background-hd_time_start)*factor;
  entity_ms+=(SDL_GetPerformanceCounter()-hd_time_background)*factor;
  if(++count==120){fprintf(stderr,"Animation midpoints: %u\n",bs_midpoints);fprintf(stderr,"HD profile: world %.3f ms, HUD %.3f ms, %d workers, %.2f fps\n",background_ms/count,entity_ms/count,hd_workers,119.0*SDL_GetPerformanceFrequency()/(hd_time_start-first));background_ms=entity_ms=count=0;}
 }
 return 1;
}

int bloodshot_render_hd(genesis_context *g,pixel_t *out,const pixel_t *native,unsigned stride,unsigned width,unsigned height){
 uint16_t projection[6];memcpy(projection,g->work_ram+0x83fa/2,sizeof(projection));
 int result=bs_render_hd_impl(g,out,native,stride,width,height);
 memcpy(g->work_ram+0x83fa/2,projection,sizeof(projection));return result;
}

int bloodshot_net_render_guest(genesis_context *g,pixel_t *out){
 if(bs_net_status()!=2 || bs_net_host() || !bs_net_guest_ready())return 0;
 if(bs_net_receive(&bs_received_state)){
  memcpy(g->work_ram,bs_received_state.ram,sizeof(bs_received_state.ram));memcpy(g->vdp->vdpmem,bs_received_state.vram,sizeof(bs_received_state.vram));
  memcpy(g->vdp->regs,bs_received_state.regs,sizeof(g->vdp->regs));memcpy(g->vdp->vsram,bs_received_state.vsram,sizeof(g->vdp->vsram));memcpy(g->vdp->colors,bs_received_state.colors,sizeof(g->vdp->colors));
  memcpy(bs_particles,bs_received_state.particles,sizeof(bs_particles));memcpy(bs_pickups,bs_received_state.pickups,sizeof(bs_pickups));
  /* Audio is the host mix, queued by the network worker. */
 }
 if(!bs_received_state.frame)return 0;
 uint16_t p1[0x170/2];memcpy(p1,g->work_ram+0x80c4/2,sizeof(p1));
 /* Keep P1 position and avatar intact for scene construction; HUD-only fields start at +0x68. */
 memcpy(g->work_ram+0x8108/2,g->work_ram+0x8278/2,0x12c);
 unsigned oldshots=shot_serial;shot_serial=bs_received_state.shots;
 int result=bloodshot_render_hd(g,out,bs_received_state.native,256,256,240);
 shot_serial=oldshots;memcpy(g->work_ram+0x80c4/2,p1,sizeof(p1));return result;
}

/* Test-only metamorphic check: another player's pose must not move this camera
   or change this player's ammo. Exercise the real HD render, not a mock. */
void bloodshot_test_view_isolation(genesis_context *g){
 if(!getenv("BLOODSHOT_TEST_NET") || bs_net_status()!=2 || rw(g,0xc8f6)!=2)return;
 static uint16_t ram[32768];memcpy(ram,g->work_ram,sizeof(ram));
 static bs_particle saved_particles[512];memcpy(saved_particles,bs_particles,sizeof(bs_particles));
 for(int i=0;i<512;i++)bs_particles[i].age=bs_particles[i].life;
 unsigned end=rl(g,0xc140)&65535;if(end>0x6000)end=0x6000;for(unsigned a=0;a<=end;a+=54)ww(g,a,0);
 unsigned own=bs_net_host()?0x80c4:0x8234,other=bs_net_host()?0x8234:0x80c4;
 ww(g,other,0);ww(g,0xc904,0);ww(g,0x8206,0);ww(g,0x81da,0);ww(g,0xc9c6,0);
 if(!bs_net_host())memcpy(g->work_ram+0x8108/2,g->work_ram+0x8278/2,0x12c);
 pixel_t *a=calloc(1920*1080,sizeof(pixel_t)),*b=calloc(1920*1080,sizeof(pixel_t));
 if(!a || !b)exit(81);
 uint16_t projection[6];memcpy(projection,g->work_ram+0x83fa/2,sizeof(projection));
 bloodshot_render_hd(g,a,bs_received_state.native,256,256,240);
 if(memcmp(projection,g->work_ram+0x83fa/2,sizeof(projection)))exit(82);
 ww(g,other+2,rw(g,other+2)+900);ww(g,other+4,rw(g,other+4)-750);ww(g,other+6,rw(g,other+6)+4096);
 if(bs_net_host()){wl(g,0x832c,0xffff829c);ww(g,0x829c,6);wl(g,0x829e,37<<16);}
 for(int vv=0;vv<2;vv++)for(int col=0;col<224;col++){views[vv][col].h=4096;views[vv][col].wall=rl(g,0xc92a);}
 if(bs_net_host()){ww(g,other+0x44,3);ww(g,other+0xfe,0);}
 /* Alternate the original render buffer just as native double buffering does. */
 ww(g,0xbab8,rw(g,0xbab8)==1?2:1);
 bloodshot_render_hd(g,b,bs_received_state.native,256,256,240);
 unsigned world=0,ammo=0,map=0,keys=0;
 for(int y=0;y<800;y++)for(int x=80;x<1920;x++)if(a[y*1920+x]!=b[y*1920+x])world++;
 for(int y=842;y<916;y++)for(int x=706;x<1214;x++)if(a[y*1920+x]!=b[y*1920+x])ammo++;
 for(int y=928;y<1051;y++)for(int x=1692;x<1845;x++)if(a[y*1920+x]!=b[y*1920+x])map++;
 for(int y=928;y<1062;y++)for(int x=26;x<218;x++)if(a[y*1920+x]!=b[y*1920+x])keys++;
 if(keys)exit(87);
 fprintf(stderr,"Local keycard panel isolated\n");
 fprintf(stderr,"View isolation %s: world=%u ammo=%u map=%u projection_restored=%d\n",bs_net_host()?"host":"guest",world,ammo,map,!memcmp(projection,g->work_ram+0x83fa/2,sizeof(projection)));fflush(stderr);
 if(world || ammo || map)exit(83);
 ww(g,own+6,rw(g,own+6)+2048);bloodshot_render_hd(g,b,bs_received_state.native,256,256,240);
 unsigned changed=0;for(int y=0;y<800;y++)for(int x=80;x<1920;x++)if(a[y*1920+x]!=b[y*1920+x])changed++;
 if(!changed)exit(84);fprintf(stderr,"Own camera responds: %u changed pixels\n",changed);
 memcpy(g->work_ram,ram,sizeof(ram));memcpy(bs_particles,saved_particles,sizeof(bs_particles));free(a);free(b);
}

/* Exercise prediction without accepting a new network snapshot. */
void bloodshot_test_prediction(genesis_context *g){
 if(bs_net_host() || bs_net_status()!=2 || rw(g,0x8234)!=1)return;
 unsigned yaw=rw(g,0x823a);bs_net_view(g,0);float before=view_sin[0],cos_before=view_cos[0];
 bs_net_mouse(512,64);bs_net_view(g,0);
 if(fabsf(view_sin[0]-before)+fabsf(view_cos[0]-cos_before)<.1f || rw(g,0x823a)!=yaw)exit(93);
 bs_net_mouse(-512,-64);bs_net_view(g,0);
 fprintf(stderr,"PASS immediate camera prediction without snapshot or authoritative mutation\n");
}
void bloodshot_test_player_art(genesis_context *g){
 if(!bs_net_host())return;
 bs_net_view(g,0);bs_prepare_directions(g,0);
 unsigned object=rl(g,0x8274)&0xffffff;if(!object || !bs_dart[33].pixels || !bs_dart[34].pixels)exit(94);
 entity_view saved=entities[0][0];uint16_t ram[0x170/2];memcpy(ram,g->work_ram+0x8234/2,sizeof(ram));
 float px=view_px[0],py=view_py[0];int duck=remote_crouch;double jump=remote_z;
 view_px[0]=0;view_py[0]=-500;uint32_t hashes[36];
 entity_view *o=&entities[0][0];*o=(entity_view){0};o->object=object;o->world_x=0;o->world_y=0;
 remote_crouch=0;remote_z=0;wl(g,0x832c,0);
 for(unsigned i=0;i<36;i++){
  ww(g,0x823a,(8192+i*16384/36)&16383);bs_player_art(g,0,0);uint32_t h=2166136261u;
  for(int j=0;j<o->width*o->height;j++)h=(h^o->mid[j])*16777619u;
  hashes[i]=h;for(unsigned j=0;j<i;j++)if(hashes[j]==h)exit(95);
 }
 int standing=o->height;remote_crouch=1;bs_player_art(g,0,0);if(o->height>=standing)exit(96);
 remote_crouch=0;remote_z=20;bs_player_art(g,0,0);if(o->z!=108)exit(97);
 /* Visible held-weapon composites, including base gun, retain distinct designs. */
 remote_z=0;ww(g,0x823a,8192);uint32_t guns[11];
 SDL_Surface *sheet=SDL_CreateRGBSurfaceWithFormat(0,2200,180,32,SDL_PIXELFORMAT_ARGB8888);
 for(unsigned gun=0;gun<11;gun++){
  ww(g,0x829c,gun);wl(g,0x832c,gun?0xffff829c:0);bs_player_art(g,0,0);uint32_t h=2166136261u;
  for(int x=0;x<o->width;x++)for(int y=0;y<o->height;y++){unsigned c=o->mid[x*o->height+y];h=(h^c)*16777619u;((uint32_t *)sheet->pixels)[y*(sheet->pitch/4)+gun*200+x]=c?g->vdp->colors[32+c]:0xff202028;}
  guns[gun]=h;for(unsigned j=0;j<gun;j++)if(guns[j]==h)exit(98);
 }
 const char *path=getenv("BLOODSHOT_TEST_PLAYER_IMAGE");if(path)SDL_SaveBMP(sheet,path);SDL_FreeSurface(sheet);
 SDL_Surface *walk=SDL_CreateRGBSurfaceWithFormat(0,1600,360,32,SDL_PIXELFORMAT_ARGB8888);
 bs_direction_state *motion=&bs_dstate[(object&65535)/2];bs_direction_state oldmotion=*motion;
 for(int side=0;side<2;side++)for(int frame=0;frame<8;frame++){
  ww(g,0x823a,side?12288:8192);motion->phase=frame*6.2831853f/8;motion->move_tick=SDL_GetTicks();motion->x=o->world_x;motion->y=o->world_y;motion->valid=1;
  bs_player_art(g,0,0);
  for(int x=0;x<o->width;x++)for(int y=0;y<o->height;y++){unsigned c=o->mid[x*o->height+y];((uint32_t *)walk->pixels)[(y+side*180)*(walk->pitch/4)+frame*200+x]=c?g->vdp->colors[32+c]:0xff202028;}
 }
 const char *walkpath=getenv("BLOODSHOT_TEST_WALK_IMAGE");if(walkpath)SDL_SaveBMP(walk,walkpath);
 unsigned changed=0;for(int y=105;y<178;y++)for(int x=0;x<200;x++)if(((uint32_t *)walk->pixels)[y*1600+x]!=((uint32_t *)walk->pixels)[y*1600+x+400])changed++;
 if(changed<100)exit(103);fprintf(stderr,"PASS articulated stride: %u changed leg pixels\n",changed);
 SDL_FreeSurface(walk);*motion=oldmotion;
 /* Verify the shared damage query keeps player/hazard damage unchanged. */
 unsigned owner=rl(g,0x5f00+0x1e),profile=rl(g,0x2d00+0x16);m68k_context cpu=*g->m68k;cpu.aregs[0]=0xffff5f00;cpu.dregs[0]=7;
 wl(g,0x5f00+0x1e,0xffff2d00);wl(g,0x2d00+0x16,0x63be);if(bloodshot_query(&cpu,0xa130da)!=14)exit(104);
 wl(g,0x5f00+0x1e,0xffff80c4);if(bloodshot_query(&cpu,0xa130da)!=7)exit(105);
 wl(g,0x5f00+0x1e,owner);wl(g,0x2d00+0x16,profile);fprintf(stderr,"PASS enemy damage x2; player damage unchanged\n");
 unsigned health=rw(g,0x81c8),hit=rw(g,0x81da),test_time=SDL_GetTicks();ww(g,0x81da,0);ww(g,0x81c8,128);bs_damage_flash(g,1,test_time);ww(g,0x81c8,120);
 if(bs_damage_flash(g,1,test_time+1)!=90 || !bs_damage_flash(g,1,test_time+251) || bs_damage_flash(g,1,test_time+362))exit(106);
 ww(g,0x81c8,health);ww(g,0x81da,hit);fprintf(stderr,"PASS damage cue hold and fade: 360 ms\n");
 memcpy(g->work_ram+0x8234/2,ram,sizeof(ram));remote_crouch=duck;remote_z=jump;view_px[0]=px;view_py[0]=py;entities[0][0]=saved;
 fprintf(stderr,"PASS player art: 36 directions, crouch height, jump elevation, 11 distinct held weapons\n");
}
