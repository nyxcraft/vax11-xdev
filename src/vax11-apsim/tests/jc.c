/* Job-control pty harness for vax11-apsim.
 *
 *   jc run      apsim probe [kernel]   -- run probe on a real pty, report exit
 *   jc stopcont apsim probe [kernel]   -- probe prints 'R', we send ^Z (expect
 *                                         stop), then SIGCONT (expect exit 0)
 *
 * forkpty() puts the child (apsim) in its own session with the pty slave as
 * controlling terminal and as fd 0/1/2, so it is the tty's foreground process
 * group -- exactly the setting a login shell has.  The ^Z we write to the
 * master is the pty line discipline's VSUSP char, which sends SIGTSTP to that
 * foreground group.
 */
#define _XOPEN_SOURCE 600
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/select.h>

/* read from master until byte 'R' (probe ready), or timeout; -1 on fail */
static int wait_ready(int fd, int secs){
	for(;;){
		fd_set r; struct timeval tv; char c; int n;
		FD_ZERO(&r); FD_SET(fd,&r); tv.tv_sec=secs; tv.tv_usec=0;
		n=select(fd+1,&r,0,0,&tv);
		if(n<0){ if(errno==EINTR) continue; return -1; }
		if(n==0) return -1;
		n=read(fd,&c,1);
		if(n==1){ if(c=='R') return 0; continue; }
		if(n<0 && errno==EINTR) continue;
		return -1;
	}
}

/* pump master->stdout while waiting for child to exit; returns wait status */
static int pump_until_exit(int master, pid_t pid){
	int st;
	for(;;){
		fd_set r; struct timeval tv; int n; pid_t w;
		FD_ZERO(&r); FD_SET(master,&r); tv.tv_sec=1; tv.tv_usec=0;
		n=select(master+1,&r,0,0,&tv);
		if(n>0 && FD_ISSET(master,&r)){
			char b[256]; int k=read(master,b,sizeof b);
			if(k>0){ fwrite(b,1,k,stderr); fflush(stderr); }
		}
		w=waitpid(pid,&st,WNOHANG);
		if(w==pid) break;
		if(w<0 && errno!=EINTR) break;
	}
	return st;
}

int main(int argc, char **argv){
	char *mode, *apsim, *probe, *kernel, kenv[128];
	char *cenv[3], *cargv[3];
	pid_t pid; int master, st;
	if(argc<4){ fprintf(stderr,"usage: %s run|stopcont apsim probe [kernel]\n",argv[0]); return 2; }
	mode=argv[1]; apsim=argv[2]; probe=argv[3]; kernel=argc>4?argv[4]:"auto";
	snprintf(kenv,sizeof kenv,"VAX11_UNIVERSE=%s",kernel);
	cenv[0]=kenv; cenv[1]="APSIM_ROOT=/"; cenv[2]=0;
	cargv[0]=apsim; cargv[1]=probe; cargv[2]=0;

	pid=forkpty(&master,0,0,0);
	if(pid<0){ perror("forkpty"); return 2; }
	if(pid==0){ execve(apsim,cargv,cenv); perror("execve"); _exit(127); }

	if(!strcmp(mode,"run")){
		st=pump_until_exit(master,pid);
		if(WIFEXITED(st)){ printf("EXIT %d\n",WEXITSTATUS(st)); return WEXITSTATUS(st)?1:0; }
		printf("KILLED by signal %d\n",WTERMSIG(st)); return 1;
	}
	if(!strcmp(mode,"stopcont")){
		char z=0x1a;				/* ^Z = VSUSP */
		if(wait_ready(master,5)<0){ printf("FAIL: no ready byte from probe\n"); kill(pid,SIGKILL); return 1; }
		if(write(master,&z,1)!=1){ perror("write ^Z"); return 2; }
		if(waitpid(pid,&st,WUNTRACED)<0){ perror("waitpid"); return 2; }
		if(!WIFSTOPPED(st)){
			printf("FAIL: expected stop after ^Z, got %s\n",
				WIFEXITED(st)?"exit":"signal-death"); return 1; }
		printf("PASS: ^Z stopped the guest (stop signal %d)\n", WSTOPSIG(st));
		kill(pid,SIGCONT);
		st=pump_until_exit(master,pid);
		if(WIFEXITED(st) && WEXITSTATUS(st)==0){
			printf("PASS: SIGCONT resumed it; guest CONT handler ran, exit 0\n"); return 0; }
		if(WIFEXITED(st)){ printf("FAIL: resumed but exit %d\n",WEXITSTATUS(st)); return 1; }
		printf("FAIL: after SIGCONT, killed by signal %d\n",WTERMSIG(st)); return 1;
	}
	if(!strcmp(mode,"shell")){
		/* guest shell forks a job, gives it the tty, wait3(WUNTRACED)s it.
		 * We just deliver ^Z to the foreground (the job) and expect the
		 * shell (top apsim) to orchestrate stop+continue and exit 0. */
		char z=0x1a;
		if(wait_ready(master,5)<0){ printf("FAIL: shell never reported ready\n"); kill(pid,SIGKILL); return 1; }
		if(write(master,&z,1)!=1){ perror("write ^Z"); return 2; }
		st=pump_until_exit(master,pid);
		if(WIFEXITED(st) && WEXITSTATUS(st)==0){
			printf("PASS: shell forked a job, ^Z stopped it, wait3(WUNTRACED) saw the stop, SIGCONT finished it\n"); return 0; }
		if(WIFEXITED(st)){ printf("FAIL: shell exit %d\n",WEXITSTATUS(st)); return 1; }
		if(WIFSTOPPED(st)){ printf("FAIL: the SHELL stopped (signal %d) -- job-control mixup\n",WSTOPSIG(st)); kill(pid,SIGKILL); return 1; }
		printf("FAIL: shell killed by signal %d\n",WTERMSIG(st)); return 1;
	}
	fprintf(stderr,"bad mode %s\n",mode); return 2;
}
