#include "serial.hpp"
#include "heap.hpp"
#include "task.hpp"
#include "interrupts.hpp"
void hostTick();
void Serial::writeString(const char* t){ if(mode<100) fputs(t,stdout); }
void Serial::writeHex8(uint8_t v){printf("%02x",v);} void Serial::writeHex16(uint16_t v){printf("%04x",v);}
void* kmallocAny(size_t n){return malloc(n);} void* kmalloc(size_t n){return malloc(n);} void kfree(void*p){free(p);}
uint32_t timerMillis(){ static int k=0; if(++k%40==0) hostTick(); return g_ms; } void cpuRelax(){hostTick();} bool timerInterruptsLive(){return true;} void taskSlice(){}
void (*g_hostTask)(void*); Task* taskStart(void(*e)(void*),void*,const char*,size_t){g_hostTask=e;return nullptr;}
uintptr_t mapDevice(uint64_t p,uint32_t){return p;} void acpiTables(void(*)(const uint8_t*,uint32_t)){} void deskMouse(int,int,int,int){}
const char* g_touchName=nullptr; bool g_touchOff=false;
uint16_t Pci::readConfig16(uint8_t,uint8_t,uint8_t,uint8_t){return 0x1022;} uint8_t Pci::readConfig8(uint8_t,uint8_t,uint8_t,uint8_t){return 0;} void Pci::writeConfig16(uint8_t,uint8_t,uint8_t,uint8_t,uint16_t){} void Pci::fillDeviceInfo(uint8_t,uint8_t,uint8_t,PciDeviceInfo*){}
bool Buffer::append(const void* p, size_t n){ if(limit&&len+n>limit)return false; data=(char*)realloc(data,len+n+1); memcpy(data+len,p,n); len+=n; data[len]=0; cap=len+1; return true; }
