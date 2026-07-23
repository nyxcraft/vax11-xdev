/* Native-trampoline regression: 20 ^C's at an interactive sh prompt.
 * sh's SIGINT handler siglongjmps back to the command loop, so the handler
 * NEVER returns -- each delivery's state must live entirely in the guest
 * sigframe (NetBSD sendsig/__sigtramp_siginfo_3/setcontext) for the frames
 * to be abandonable.  A host-side per-delivery slot leaks one level per ^C
 * and killed the shell at 16 ("signal nesting too deep") before apsim
 * delivered via the registered libc trampoline.
 *
 *   intrjmp apsim /path/to/rescue/sh
 *
 * PASS = after 20 ^C's the shell still evaluates a command and exits.
 */
#define _XOPEN_SOURCE 700
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/select.h>

static int m;
static void drain(int ms){
	while(ms>0){
		fd_set r; struct timeval t; char b[2048]; int n;
		FD_ZERO(&r); FD_SET(m,&r); t.tv_sec=0; t.tv_usec=100000;
		if(select(m+1,&r,0,0,&t)>0){ n=read(m,b,sizeof b); if(n<=0) return; }
		ms-=100;
	}
}
int main(int argc, char **argv)
{
	char *env[]={"TERM=dumb","HOME=/",0}, *a[4], b[512]; int i, n, st;
	pid_t pid;
	if(argc<3){ fprintf(stderr,"usage: %s apsim sh\n",argv[0]); return 2; }
	a[0]=argv[1]; a[1]=argv[2]; a[2]="-i"; a[3]=0;
	pid=forkpty(&m,0,0,0);
	if(pid<0){ perror("forkpty"); return 2; }
	if(pid==0){ execve(argv[1],a,env); _exit(127); }
	drain(800);
	for(i=0;i<20;i++){ if(write(m,"\003",1)!=1) break; drain(200); }
	if(write(m,"echo al${x}ive\n",15)!=15){ perror("write"); return 2; }
	n=0; drain(0);
	{	/* collect up to 2s of output looking for the un-echoable token */
		int ms=2000;
		while(ms>0 && n<(int)sizeof b-1){
			fd_set r; struct timeval t; int k;
			FD_ZERO(&r); FD_SET(m,&r); t.tv_sec=0; t.tv_usec=200000;
			if(select(m+1,&r,0,0,&t)>0){
				k=read(m,b+n,sizeof b-1-n); if(k<=0) break; n+=k;
				b[n]=0; if(strstr(b,"alive")) break;
			}
			ms-=200;
		}
		b[n]=0;
	}
	if(!strstr(b,"alive")){
		printf("FAIL: shell dead after 20 SIGINT-longjmp handlers\n");
		kill(pid,SIGKILL); waitpid(pid,&st,0); return 1; }
	write(m,"exit\n",5);
	if(waitpid(pid,&st,0)<0){ perror("waitpid"); return 2; }
	if(WIFEXITED(st)){
		printf("PASS: 20 ^C-longjmp deliveries, shell alive and exited cleanly\n");
		return 0; }
	printf("FAIL: shell killed by signal %d\n",WTERMSIG(st));
	return 1;
}
