/* generic pty driver: run cmd under a pty, feed script bytes with delays,
 * dump all output.  usage: ptydrive 'input\nbytes' cmd args... ; \xNN escapes; @N = sleep N00ms */
#define _XOPEN_SOURCE 700
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/select.h>
extern char **environ;
static int m;
static void drain(int ms){ while(ms>0){fd_set r;FD_ZERO(&r);FD_SET(m,&r);struct timeval t={0,100000};
  if(select(m+1,&r,0,0,&t)>0){char b[4096];int n=read(m,b,sizeof b);if(n>0)fwrite(b,1,n,stdout); else return;} ms-=100;}}
int main(int c,char**v){
  struct winsize ws={24,80,0,0};
  pid_t p=forkpty(&m,0,0,&ws); if(!p){execve(v[2],v+2,environ);_exit(127);}
  drain(1000);
  for(char*s=v[1];*s;s++){
    if(*s=='@'){ drain((s[1]-'0')*300); s++; continue; }
    char ch=*s;
    if(ch=='\\'&&s[1]=='n'){ch='\n';s++;}
    else if(ch=='\\'&&s[1]=='e'){ch=033;s++;}
    else if(ch=='\\'&&s[1]>='0'&&s[1]<='7'){		/* \NNN octal control byte */
      int v=0,k=0; s++; while(k<3&&*s>='0'&&*s<='7'){v=v*8+(*s-'0');s++;k++;} s--; ch=(char)v;}
    if(write(m,&ch,1)!=1)break; usleep(60000);
  }
  drain(1500);
  int st; if(waitpid(p,&st,WNOHANG)==0){ write(m,"\003",1); drain(500); kill(p,SIGKILL); waitpid(p,&st,0);}
  fprintf(stderr,"\n[exit %s %d]\n",WIFEXITED(st)?"code":"sig",WIFEXITED(st)?WEXITSTATUS(st):WTERMSIG(st));
  return 0;}
