/* Interactive-signal test with a REAL NetBSD binary: ^Z must suspend a guest
 * blocked in read(), and SIGCONT must resume it -- the path a job-control
 * shell relies on, and the one that only works once forwarded signals are
 * installed WITHOUT SA_RESTART (so the blocking read returns EINTR and the
 * pending stop can be delivered) and sigsuspend/sigpause don't race.
 *
 *   catstop apsim /path/to/rescue/cat
 *
 * forkpty gives cat a controlling pty; we feed a line (cat echoes it), send
 * ^Z (VSUSP -> SIGTSTP to the foreground group), assert the guest STOPS via
 * waitpid(WUNTRACED), then SIGCONT and assert it resumes and exits on EOF.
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
#include <time.h>

static int readtimeout(int fd, char *buf, int n, int secs)
{
	fd_set r; struct timeval tv; FD_ZERO(&r); FD_SET(fd,&r);
	tv.tv_sec=secs; tv.tv_usec=0;
	if(select(fd+1,&r,0,0,&tv)<=0) return -1;
	return read(fd,buf,n);
}

int main(int argc, char **argv)
{
	int m, st, stopsig; char *env[]={"APSIM_ROOT=",0}, *a[3]; char b[256]; int n;
	pid_t pid;
	if(argc<3){ fprintf(stderr,"usage: %s apsim cat\n",argv[0]); return 2; }
	a[0]=argv[1]; a[1]=argv[2]; a[2]=0;
	pid=forkpty(&m,0,0,0);
	if(pid<0){ perror("forkpty"); return 2; }
	if(pid==0){ execve(argv[1],a,env); _exit(127); }

	usleep(500000);					/* let cat finish libc startup + first read() */
	if(write(m,"hello vax\n",10)!=10){ perror("write"); return 2; }
	n=readtimeout(m,b,sizeof b-1,10);		/* cat echoes it (line discipline + cat) */
	if(n<=0){ printf("FAIL: no echo from cat\n"); kill(pid,SIGKILL); return 1; }
	b[n]=0;

	{ char z=032; if(write(m,&z,1)!=1){ perror("write ^Z"); return 2; } }	/* ^Z */
	if(waitpid(pid,&st,WUNTRACED)<0){ perror("waitpid"); return 2; }
	if(!WIFSTOPPED(st)){
		printf("FAIL: ^Z did not stop cat (%s)\n", WIFEXITED(st)?"exited":"signaled");
		kill(pid,SIGKILL); return 1; }
	stopsig=WSTOPSIG(st);

	kill(pid,SIGCONT);				/* resume, then EOF -> cat exits */
	{ char eof=004; write(m,&eof,1); }
	if(waitpid(pid,&st,0)<0){ perror("waitpid2"); return 2; }
	if(WIFEXITED(st) && WEXITSTATUS(st)==0){
		/* exit 0 asserts the RESUMED read restarted transparently: without
		 * kernel ERESTART semantics cat exits 1 ("Interrupted system call") */
		printf("PASS: ^Z suspended a real blocking cat (stop sig %d), SIGCONT+EOF resumed it cleanly\n",
			stopsig);
		return 0; }
	if(WIFEXITED(st)){
		printf("FAIL: cat resumed but exited %d (read not restarted after stop?)\n",
			WEXITSTATUS(st));
		return 1; }
	printf("FAIL: after SIGCONT, cat killed by signal %d\n",WTERMSIG(st));
	return 1;
}
