#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <unistd.h>
#include <sys/wait.h>
#include <vector>
#include <string>
#include "touch.hpp"
#include "aml.hpp"
#include "pci.hpp"
static uint32_t g_ms=0; static int mode=0; // 0 normal, 1 slow start, 2 no _DSM, 3 dead bus, 4 nobody at the address
// ---- the pad
static std::vector<uint8_t> rd={0x05,0x0D,0x09,0x05,0xA1,0x01,0x85,0x04};
static void build(){ for(int f=0;f<3;f++){ const uint8_t a[]={0x05,0x0D,0x09,0x22,0xA1,0x02,0x15,0,0x25,1,0x09,0x47,0x09,0x42,0x95,2,0x75,1,0x81,2,0x95,1,0x75,4,0x25,15,0x09,0x51,0x81,2,0x75,2,0x81,3,0x05,1,0x15,0,0x26,0x80,0x0C,0x75,16,0x55,0x0E,0x65,0x11,0x09,0x30,0x35,0,0x46,0x1A,4,0x95,1,0x81,2,0x46,0x9A,2,0x26,0x80,7,0x09,0x31,0x81,2,0xC0}; rd.insert(rd.end(),a,a+sizeof(a)); }
 const uint8_t b[]={0x05,0x0D,0x09,0x54,0x25,5,0x75,8,0x95,1,0x81,2,0x05,9,0x09,1,0x25,1,0x75,1,0x81,2,0x75,7,0x81,3,0xC0,0x05,0x0D,0x09,0x0E,0xA1,1,0x85,3,0x09,0x22,0xA1,0,0x09,0x52,0x25,10,0x75,8,0x95,1,0xB1,2,0xC0,0xC0}; rd.insert(rd.end(),b,b+sizeof(b)); }
static bool fingerMode=false; static int resets=0; static std::deque<std::vector<uint8_t>> reports;
static std::vector<uint8_t> answer(const std::vector<uint8_t>& w){
  if(w.empty()){ if(reports.empty()) return {0,0}; auto r=reports.front(); reports.pop_front(); return r; }
  int a=w[0]|w[1]<<8;
  if(a==(mode==2?0x20:1)){ uint8_t d[30]={30,0,0,1,(uint8_t)rd.size(),(uint8_t)(rd.size()>>8),0x21,0,0x24,0,64,0,0x25,0,0,0,5,0,6,0,0xF3,0x04,0x18,7}; return {d,d+30}; }
  if(a==0x21) return rd;
  return {}; }
static void order(const std::vector<uint8_t>& w){ if(w.size()<4||(w[0]|w[1]<<8)!=5) return; if(w[3]==1){resets++;reports.push_back({0,0});} if(w[3]==3&&(w[2]&15)==3&&w.size()>=10&&w[4]==6&&w[9]==3) fingerMode=true; }
// ---- the controller
static uint32_t regs[256]; static std::deque<uint8_t> rx; static std::vector<uint8_t> w,ans; static size_t ap=0; static bool started=false; static int typeAsked=0; static bool aborted=false; static long moves=0;
uint32_t modelRead(uintptr_t b,int r){ if(b!=0xFEDC5000){printf("wrong bus %lx\n",(long)b);abort();} moves++;
  switch(r){ case 0xFC: if(mode==3||(mode==1&&typeAsked++<4))return 0xFFFFFFFF; return 0x44570140; case 0xF4: return 0x3F<<16|0x1F<<8; case 0x9C: return regs[0x6C/4]&1; case 0x70: return 2|4; case 0x78: return rx.size(); case 0x34: return aborted?0x40:0; case 0x54: aborted=false; return 0;
  case 0x10:{ if(rx.empty()){printf("reads an empty queue\n");abort();} uint8_t v=rx.front(); rx.pop_front(); return v;} } return 0; }
void modelWrite(uintptr_t,int r,uint32_t v){ if(r==0x204){printf("Intel's reset register used\n");abort();} if(r&3||r>0xFF)abort(); regs[r/4]=v; if(r==0x6C&&!(v&1)){rx.clear();w.clear();started=false;}
  if(r!=0x10)return; if(!(regs[0x6C/4]&1)){printf("data while off\n");abort();}
  if(mode==4||regs[1]!=0x15){aborted=true;w.clear();started=false;return;}
  if(v&0x100){ if(!started){ans=answer(w);ap=0;started=true;} if(rx.size()>=32){printf("overrun\n");abort();} rx.push_back(ap<ans.size()?ans[ap]:0xFF);ap++; } else w.push_back(v);
  if(v&0x200){ if(!started)order(w); w.clear(); started=false; } }
// ---- the kernel around it
#include "stubs.inc"
static Fingers last; static int calls=0; void touchMoved(const Fingers& f){ last=f; calls++; printf("fingers %d of %dx%d:",f.count,f.w,f.h); for(int i=0;i<f.count;i++)printf(" (%d,%d)",f.at[i].x,f.at[i].y); puts(""); }
struct Done{};
static std::vector<uint8_t> frame(int x1,int y1,int x2,int y2,int n){ std::vector<uint8_t> r={0,0,4}; auto f=[&](bool on,int id,int x,int y){ r.push_back((on?3:0)|id<<2); r.push_back(x);r.push_back(x>>8);r.push_back(y);r.push_back(y>>8); }; f(n>0,0,x1,y1); f(n>1,1,x2,y2); f(0,2,0,0); r.push_back(n); r.push_back(0); r[0]=r.size(); return r; }
void hostTick(){ g_ms++; static int fed=0; if(fingerMode&&reports.empty()&&fed<3&&(resets>0)){ fed++; reports.push_back(fed==1?frame(1600,960,0,0,1):fed==2?frame(800,480,2400,1440,2):frame(0,0,0,0,0)); } if(g_ms>60000||calls>=3) throw Done(); }
static std::vector<uint8_t> load(const char*p){ FILE*f=fopen(p,"rb"); std::vector<uint8_t> b(1<<16); b.resize(fread(b.data(),1,b.size(),f)); fclose(f); return b; }
extern void (*g_hostTask)(void*);
int main(int c,char**v){ build(); mode=atoi(v[2]); auto t=load(v[1]);
  if(mode==2){ for(size_t i=0;i+4<t.size();i++) if(!memcmp(&t[i],"_DSM",4)) t[i+3]='X'; }
  AmlDoor d={}; d.move=[](uint8_t,uint64_t,int,uint64_t*v,bool w,uint32_t){ if(!w)*v=0; return true; }; d.notify=[](AmlName*,uint32_t){}; d.wait=[](uint32_t){}; d.clock=[]{return g_ms;}; d.lock=[](bool){return true;}; d.stackLeft=[]()->size_t{return 1<<18;};
  if(mode>=100){ // damaged tables
    srand(mode); int alive=0; for(int i=0;i<(c>3?atoi(v[3]):0);i++){ auto k=t; int from=36; for(int q=rand()%6+1;q;q--) k[from+rand()%(k.size()-from)]=rand()%4?rand():(uint8_t[]){0,0xFF,0x8E,0x86,0x79,1}[rand()%6];
        fflush(stdout); pid_t kid=fork(); if(kid){int st;waitpid(kid,&st,0); if(!WIFEXITED(st)||WEXITSTATUS(st)>1){printf("BROKEN at %d: %x\n",i,st);return 1;} alive+=WEXITSTATUS(st);continue;} amlOpen(d,true); amlLoad(k.data(),k.size()); amlInit(); g_padPlaces=-1; touchAskFirmware(true); _exit(g_padPlaces>0); } printf("damaged: done, %d with a pad\n",alive); return 0; }
  amlOpen(d,true); if(!amlLoad(t.data(),t.size()))puts("broken table"); amlInit(); touchAskFirmware(true);
  for(int i=0;i<g_padPlaces;i++)printf("place %lx %x %d\n",(long)g_padPlace[i].bus,g_padPlace[i].address,g_padPlace[i].where);
  touchI2cStart(); try{ g_hostTask(nullptr);}catch(Done&){} 
  printf("mode %d: %s, finger mode %d, resets %d, frames %d, %u ms\n",mode,g_touchName?g_touchName:"none",fingerMode,resets,calls,g_ms); }
