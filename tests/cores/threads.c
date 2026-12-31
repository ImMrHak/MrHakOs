// Runs inside MrHakOS, as a program for Linux: threads that calculate, lock, wait for each other,
// take memory and give it back; forks while others write; signals; programs that are ended.
// Prints "ALL DONE bad 0" if nothing went wrong. See threads.sh.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <math.h>
#include <sched.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec/1e9;}
static volatile double sink;
__attribute__((noinline,noipa)) static double work(int n){double x=1.0001;for(int i=0;i<n;i++)x=x*1.0000001+sin(x)*1e-9;return x;}
static void*calc(void*a){double r=work(30000000);*(double*)a=r;return 0;}
static pthread_mutex_t m=PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t cv=PTHREAD_COND_INITIALIZER; static long counter; static atomic_long at;
static void*lock(void*a){for(int i=0;i<300000;i++){pthread_mutex_lock(&m);counter++;pthread_mutex_unlock(&m);atomic_fetch_add(&at,1);}return 0;}
static int turn; static void*pp(void*a){int me=(int)(long)a;for(int i=0;i<5000;i++){pthread_mutex_lock(&m);while(turn!=me)pthread_cond_wait(&cv,&m);turn=!me;pthread_cond_broadcast(&cv);pthread_mutex_unlock(&m);}return 0;}
static atomic_int stop,bad;
static void*maps(void*a){unsigned s=(unsigned)(long)a+1;while(!stop){size_t n=(1+rand_r(&s)%40)*4096;unsigned char*p=mmap(0,n,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);if(p==MAP_FAILED){bad++;break;}for(size_t i=0;i<n;i+=512)if(p[i])bad++;memset(p,(int)s&255,n);unsigned char w=s&255;for(volatile int k=0;k<20000;k++);for(size_t i=0;i<n;i+=511)if(p[i]!=w)bad++;if(s&256)mprotect(p,n,1);munmap(p,n);}return 0;}
static int*shared; static void*writer(void*a){int i=(int)(long)a;while(!stop)shared[i*1024]++;return 0;}
static volatile sig_atomic_t hits; static void on(int s){hits++;}
int main(void){
  setvbuf(stdout,0,_IONBF,0);
  printf("cpus %ld\n",sysconf(_SC_NPROCESSORS_ONLN));
  double r0,r[4],t=now();calc(&r0);double one=now()-t;
  pthread_t p[8];t=now();for(int i=0;i<4;i++)pthread_create(&p[i],0,calc,&r[i]);for(int i=0;i<4;i++)pthread_join(p[i],0);double four=now()-t;
  for(int i=0;i<4;i++)if(r[i]!=r0)bad++;
  printf("one %.2f s, four at once %.2f s, bad %d\n",one,four,bad);
  t=now();for(int i=0;i<4;i++)pthread_create(&p[i],0,lock,0);for(int i=0;i<4;i++)pthread_join(p[i],0);
  printf("mutex %ld atomic %ld %.2f s\n",counter,at,now()-t);
  t=now();for(long i=0;i<2;i++)pthread_create(&p[i],0,pp,(void*)i);for(int i=0;i<2;i++)pthread_join(p[i],0);printf("cond %.2f s\n",now()-t);
  for(long i=0;i<6;i++)pthread_create(&p[i],0,maps,(void*)i);sleep(4);stop=1;for(int i=0;i<6;i++)pthread_join(p[i],0);printf("maps bad %d\n",bad);
  stop=0;shared=mmap(0,16384,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);for(long i=0;i<4;i++)pthread_create(&p[i],0,writer,(void*)i);
  t=now();int f=0;while(now()-t<4){pid_t c=fork();if(!c){int v[4];for(int i=0;i<4;i++)v[i]=shared[i*1024];work(200000);for(int i=0;i<4;i++)if(shared[i*1024]!=v[i])_exit(1);_exit(0);}int st;waitpid(c,&st,0);if(st)bad++;f++;}
  stop=1;for(int i=0;i<4;i++)pthread_join(p[i],0);printf("forks %d bad %d\n",f,bad);
  signal(SIGALRM,on);struct itimerspec it={{0,5000000},{0,5000000}};timer_t id;struct sigevent ev={0};ev.sigev_notify=SIGEV_SIGNAL;ev.sigev_signo=SIGALRM;if(timer_create(CLOCK_MONOTONIC,&ev,&id)||timer_settime(id,0,&it,0))printf("no timer\n");
  double q=work(30000000);printf("signals %d same %d\n",(int)hits,q==r0);
  for(int i=0;i<6;i++)if(!fork()){for(;;)sink=work(1000);}
  usleep(300000);signal(SIGTERM,SIG_IGN);kill(0,SIGTERM);int k=0;while(wait(0)>0||hits&&k==0&&0)k++;printf("killed %d\n",k);
  if(!fork()){for(volatile long i=0;i<30000000;i++);*(volatile int*)8=1;}int st;wait(&st);printf("crash signal %d\n",WTERMSIG(st));
  if(!fork()){for(volatile long i=0;i<30000000;i++);volatile int z=0;printf("%d",5/z);}wait(&st);printf("divide signal %d\n",WTERMSIG(st));
  printf("ALL DONE bad %d\n",bad);}
