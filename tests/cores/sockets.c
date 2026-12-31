// A program that offers a service and six that use it at once, all in one: connect, accept, poll,
// epoll, half-full buffers. Prints "sockets bad 0". Run by threads.sh.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
static int bad; 
#define OK(x) do{ if(!(x)){ bad++; printf("line %d errno %d\n",__LINE__,errno);} }while(0)
static int port;
static void*client(void*a){ long id=(long)a; int s=socket(AF_INET,SOCK_STREAM,0); struct sockaddr_in to={.sin_family=AF_INET,.sin_port=htons(port),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
 OK(!connect(s,(void*)&to,sizeof to)); static __thread char b[300000],r[300000]; for(int i=0;i<300000;i++)b[i]=i*7+id; size_t w=0,g=0; int fl=fcntl(s,F_GETFL); fcntl(s,F_SETFL,fl|O_NONBLOCK);
 while(g<sizeof r){ struct pollfd p={s,POLLIN|(w<sizeof b?POLLOUT:0),0}; OK(poll(&p,1,5000)==1); if(p.revents&POLLOUT&&w<sizeof b){ssize_t n=write(s,b+w,sizeof b-w); if(n>0)w+=n; else OK(errno==EAGAIN); if(w==sizeof b)shutdown(s,SHUT_WR);} if(p.revents&POLLIN){ssize_t n=read(s,r+g,sizeof r-g); if(n<=0){OK(n<0&&errno==EAGAIN); if(!n)break;} else g+=n;} }
 OK(g==sizeof r&&!memcmp(b,r,sizeof r)); close(s); return 0; }
static void*echo(void*a){ int c=(int)(long)a; char b[5000]; ssize_t n,t=0; while(t<300000&&(n=read(c,b,sizeof b))>0){ t+=n; for(ssize_t k=0;k<n;){ssize_t m=write(c,b+k,n-k); if(m<=0){OK(0);break;} k+=m;} } char x; OK(t==300000); read(c,&x,1); close(c); return 0; }
int main(void){ setvbuf(stdout,0,_IONBF,0); int l=socket(AF_INET,SOCK_STREAM,0); int one=1; setsockopt(l,SOL_SOCKET,SO_REUSEADDR,&one,4); struct sockaddr_in me={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
 OK(!bind(l,(void*)&me,sizeof me)); OK(!listen(l,8)); socklen_t n=sizeof me; OK(!getsockname(l,(void*)&me,&n)); port=ntohs(me.sin_port); printf("port %s\n",port?"given":"none");
 int l2=socket(AF_INET,SOCK_STREAM,0); struct sockaddr_in same=me; OK(bind(l2,(void*)&same,sizeof same)<0&&errno==EADDRINUSE); same.sin_port=htons(1); OK(connect(l2,(void*)&same,sizeof same)<0&&errno==ECONNREFUSED);
 fcntl(l,F_SETFL,O_NONBLOCK); OK(accept(l,0,0)<0&&errno==EAGAIN); int e=epoll_create1(0); struct epoll_event ev={EPOLLIN,{.fd=l}}; epoll_ctl(e,EPOLL_CTL_ADD,l,&ev); OK(epoll_wait(e,&ev,1,50)==0);
 pthread_t c[6],w[6]; for(long i=0;i<6;i++)pthread_create(&c[i],0,client,(void*)i); int got=0; while(got<6){ OK(epoll_wait(e,&ev,1,5000)==1); int s=accept4(l,0,0,0); if(s>=0)pthread_create(&w[got++],0,echo,(void*)(long)s); else if(errno!=EAGAIN)break; }
 for(int i=0;i<6;i++){pthread_join(c[i],0);pthread_join(w[i],0);}
 printf("sockets bad %d\n",bad); return bad; }
