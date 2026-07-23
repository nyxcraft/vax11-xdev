/* Interactive job-control session driver: a mini-expect over a pty.
 *
 *   session apsim shell pathdir
 *
 * Spawns `apsim shell -i` on a fresh pty (forkpty: new session, controlling
 * terminal) and drives a real job-control dialogue:
 *
 *   cat            start a foreground job that reads the tty
 *   ^Z             line discipline VSUSP -> SIGTSTP -> shell reports Suspended
 *   jobs           the job table shows the suspended cat
 *   fg             resume it in the foreground
 *   hello vax      cat echoes the line back
 *   ^D             cat sees EOF and exits
 *   exit           shell exits
 *
 * Every step is asserted with a timeout, so a hang or a missing report fails
 * rather than blocking.  PATH is forced to `pathdir` so `cat` is the guest's
 * own binary.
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

static int master;
static char ring[65536];
static size_t rlen;

/* pump pty output into the ring until `pat` appears (anywhere, incl. before
 * this call) or `secs` elapse; echoes new output to stderr for the log */
static int expect(const char *pat, int secs)
{
	time_t end = time(0) + secs;
	if (rlen && strstr(ring, pat)) return 0;
	for (;;) {
		fd_set r; struct timeval tv; int n;
		time_t now = time(0);
		if (now >= end) { fprintf(stderr, "\n[expect TIMEOUT: %s]\n", pat); return -1; }
		FD_ZERO(&r); FD_SET(master, &r);
		tv.tv_sec = end - now; tv.tv_usec = 0;
		n = select(master + 1, &r, 0, 0, &tv);
		if (n <= 0) { if (n < 0 && errno == EINTR) continue;
			fprintf(stderr, "\n[expect TIMEOUT: %s]\n", pat); return -1; }
		n = read(master, ring + rlen, sizeof ring - rlen - 1);
		if (n <= 0) { fprintf(stderr, "\n[pty EOF waiting for: %s]\n", pat); return -1; }
		fwrite(ring + rlen, 1, n, stderr); fflush(stderr);
		rlen += n; ring[rlen] = 0;
		if (strstr(ring, pat)) return 0;
	}
}
static void mark(void){ rlen = 0; ring[0] = 0; }	/* only match NEW output */
static void sendstr(const char *s){ write(master, s, strlen(s)); }

int main(int argc, char **argv)
{
	char pathenv[512], *cenv[5], *cargv[4];
	pid_t pid; int st, ok = 1;
	if (argc < 4) { fprintf(stderr, "usage: %s apsim shell pathdir\n", argv[0]); return 2; }
	snprintf(pathenv, sizeof pathenv, "APSIM_ENV=PATH=%s|HOME=/|TERM=dumb", argv[3]);
	cenv[0] = pathenv; cenv[1] = "APSIM_ROOT="; cenv[2] = 0;
	cargv[0] = argv[1]; cargv[1] = argv[2]; cargv[2] = "-i"; cargv[3] = 0;

	pid = forkpty(&master, 0, 0, 0);
	if (pid < 0) { perror("forkpty"); return 2; }
	if (pid == 0) { execve(argv[1], cargv, cenv); perror("execve"); _exit(127); }

#define STEP(what, send, pat, secs) do { \
	fprintf(stderr, "\n--- %s ---\n", what); \
	if (send) sendstr(send); \
	if (expect(pat, secs)) { ok = 0; goto out; } } while (0)

	STEP("wait for prompt",        NULL,          "% ",        15);
	mark();
	STEP("start cat (fg job)",     "cat\n",       "cat",       10);
	mark();
	STEP("^Z suspends it",         "\032",        "Suspended", 10);
	mark();
	STEP("jobs shows it",          "jobs\n",      "Suspended", 10);
	if (!strstr(ring, "cat")) { fprintf(stderr, "[jobs output lacks 'cat']\n"); ok = 0; goto out; }
	mark();
	STEP("fg resumes it",          "fg\n",        "cat",       10);
	mark();
	STEP("cat echoes a line",      "hello vax\n", "hello vax\r\nhello vax", 10);
	mark();
	STEP("^D ends cat, prompt",    "\004",        "% ",        10);
	mark();
	sendstr("exit\n");
out:
	kill(pid, SIGKILL); waitpid(pid, &st, 0);
	fprintf(stderr, "\n");
	if (ok) { printf("PASS: interactive job-control session (cat, ^Z, jobs, fg, resume, EOF)\n"); return 0; }
	printf("FAIL: interactive job-control session\n"); return 1;
}
