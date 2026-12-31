#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
struct Who { uint8_t address[6], kind; };
void btC1(const uint8_t*,const uint8_t*,const uint8_t*,const uint8_t*,const Who&,const Who&,uint8_t*); void btS1(const uint8_t*,const uint8_t*,const uint8_t*,uint8_t*); void btAh(const uint8_t*,const uint8_t*,uint8_t*);
void btF4(const uint8_t*,const uint8_t*,const uint8_t*,uint8_t,uint8_t*); void btF5(const uint8_t*,const uint8_t*,const uint8_t*,const Who&,const Who&,uint8_t*,uint8_t*); void btF6(const uint8_t*,const uint8_t*,const uint8_t*,const uint8_t*,const uint8_t*,const Who&,const Who&,uint8_t*);
#include "hid.hpp"
enum Part : uint8_t {A}; struct Field { uint8_t report; Part part; uint8_t size, first; uint16_t bit, count; };
struct Layout { Field field[40]; int fields; HidKeys extra; bool hasExtra; struct { uint16_t handle; uint8_t id; } report[12]; int reports; };
struct Moves { bool mouse, keys; int x, y, wheel, buttons; uint8_t boot[8]; };
void btLayout(Layout&,const uint8_t*,size_t); void btReport(const Layout&,uint8_t,const uint8_t*,size_t,Moves&);
typedef std::vector<uint8_t> V;
static V rev(const char*h){V v;for(size_t i=0;h[i];i+=2)v.insert(v.begin(),(uint8_t)strtol(std::string(h+i,2).c_str(),0,16));return v;}
static void is(const char*n,const uint8_t*got,const char*want){V w=rev(want);printf("%s %s\n",n,memcmp(got,w.data(),w.size())?"WRONG":"ok");}
int main(){ uint8_t o[16],q[16]; V k(16,0);
 btC1(k.data(),rev("5783D52156AD6F0E6388274EC6702EE0").data(),rev("07071000000101").data(),rev("05000800000302").data(),{{0xA6,0xA5,0xA4,0xA3,0xA2,0xA1},1},{{0xB6,0xB5,0xB4,0xB3,0xB2,0xB1},0},o); is("c1",o,"1e1e3fef878988ead2a74dc5bef13b86");
 btS1(k.data(),rev("000F0E0D0C0B0A091122334455667788").data(),rev("010203040506070899AABBCCDDEEFF00").data(),o); is("s1",o,"9a1fe1f0e8b0f49b5b4216ae796da062");
 btAh(rev("ec0234a357c8ad05341010a60a397d9b").data(),rev("708194").data(),o); is("ah",o,"0dfbaa");
 btF4(rev("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6").data(),rev("55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd").data(),rev("d5cb8454d177733effffb2ec712baeab").data(),0,o); is("f4",o,"f2c916f107a9bd1cf1eda1bea974872d");
 Who a1={{0xce,0xbf,0x37,0x37,0x12,0x56},0},a2={{0xc1,0xcf,0x2d,0x70,0x13,0xa7},0};
 btF5(rev("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698").data(),rev("d5cb8454d177733effffb2ec712baeab").data(),rev("a6e8e7cc25a75f6e216583f7ff3dc4cf").data(),a1,a2,q,o); is("f5 mac",q,"2965f176a1084a02fd3f6a20ce636e20"); is("f5 ltk",o,"6986791169d7cd23980522b594750a38");
 btF6(rev("2965f176a1084a02fd3f6a20ce636e20").data(),rev("d5cb8454d177733effffb2ec712baeab").data(),rev("a6e8e7cc25a75f6e216583f7ff3dc4cf").data(),rev("12a3343bb453bb5408da42d20c2d0fc8").data(),rev("010102").data(),a1,a2,o); is("f6",o,"e3c473989cd0e8c5d26c0b09da958f61");
 srand(3); const uint8_t items[]={0x05,0x01,0x05,0x07,0x05,0x09,0x05,0x0C,0x19,0xE0,0x29,0xE7,0x75,0x95,0x81,0x02,0x06,0x85,0xA1,0xC0,0x30,0x31,0x38,0x08,0x10,1,0x26,0x0A,0x09};
 for(int t=0;t<3000000;t++){ int n=rand()%90; uint8_t*b=(uint8_t*)malloc(n?n:1); for(int i=0;i<n;i++)b[i]=rand()%5?items[rand()%sizeof(items)]:rand(); Layout l; memset(&l,0,sizeof(l)); btLayout(l,b,n); int m=rand()%24; uint8_t*r=(uint8_t*)malloc(m?m:1); for(int i=0;i<m;i++)r[i]=rand(); Moves mv; mv.buttons=0; btReport(l,l.fields?l.field[0].report:0,r,m,mv); if(l.hasExtra)hidDown(l.extra,r,m); free(b);free(r);} puts("report layouts: 3 million done"); }
