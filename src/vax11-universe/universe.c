/*
 * vax11-universe -- select one coherent VAX UNIX tool/runtime environment.
 *
 * usage: vax11-universe [--show | --list]
 *        vax11-universe --emit UNIVERSE
 *        vax11-universe UNIVERSE
 *        vax11-universe UNIVERSE -- command [arg ...]
 *
 * A process cannot alter its parent shell.  --emit therefore writes shell
 * commands for eval; those commands install a function and alias of our own
 * name, so later `vax11-universe NAME' changes the current shell directly.
 * Without --emit, a configured interactive subshell is the historical
 * universe(1) behavior.
 */
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct universe {
	const char *name;
	const char *apsim;
	const char *description;
};

static const struct universe Universes[] = {
	{ "32v",     "v7",     "UNIX/32V (V7-lineage VAX ABI)" },
	{ "3bsd",    "3",      "3BSD" },
	{ "bsd40",   "4.1",    "4.0BSD" },
	{ "bsd41",   "4.1",    "4.1BSD" },
	{ "bsd41c",  "4.1",    "4.1cBSD" },
	{ "bsd42",   "4.2",    "4.2BSD" },
	{ "bsd43",   "4.3",    "4.3BSD" },
	{ "sys3",    "sys3",   "UNIX System III" },
	{ "svr2",    "svr2",   "UNIX System V Release 2" },
	{ "ultrix",  "ultrix", "Ultrix-32" },
	{ "net2",    "net2",   "4.3BSD-Reno / Net/2" },
	{ "bsd44",   "4.4",    "4.4BSD" },
	{ "netbsd",  "netbsd", "NetBSD/vax" },
	{ NULL, NULL, NULL }
};

static const char *Prog = "vax11-universe";

static void
usage(FILE *f)
{
	fprintf(f,
	    "usage: %s [--show | --list]\n"
	    "       %s --emit UNIVERSE\n"
	    "       %s UNIVERSE\n"
	    "       %s UNIVERSE -- command [arg ...]\n",
	    Prog, Prog, Prog, Prog);
}

static int
same(const char *a, const char *b)
{
	for (;;) {
		int ca, cb;

		while (*a == '.' || *a == '-' || *a == '/')
			a++;
		while (*b == '.' || *b == '-' || *b == '/')
			b++;
		ca = (unsigned char)*a++;
		cb = (unsigned char)*b++;

		if (ca >= 'A' && ca <= 'Z')
			ca += 'a' - 'A';
		if (cb >= 'A' && cb <= 'Z')
			cb += 'a' - 'A';
		if (ca != cb || !ca)
			return ca == cb;
	}
}

static const struct universe *
lookup(const char *name)
{
	const struct universe *u;

	for (u = Universes; u->name; u++)
		if (same(name, u->name))
			return u;

	if (same(name, "v7"))
		return &Universes[0];
	if (same(name, "bsd3"))
		return &Universes[1];
	if (same(name, "4.0") || same(name, "4bsd"))
		return &Universes[2];
	if (same(name, "4.1"))
		return &Universes[3];
	if (same(name, "4.1c"))
		return &Universes[4];
	if (same(name, "4.2"))
		return &Universes[5];
	if (same(name, "4.3") || same(name, "ucb"))
		return &Universes[6];
	if (same(name, "system3") || same(name, "iii"))
		return &Universes[7];
	if (same(name, "sysv") || same(name, "s5") || same(name, "att"))
		return &Universes[8];
	if (same(name, "ult"))
		return &Universes[9];
	if (same(name, "reno"))
		return &Universes[10];
	if (same(name, "4.4"))
		return &Universes[11];
	if (same(name, "nbsd"))
		return &Universes[12];
	return NULL;
}

/* Single-quote one string for re-reading by a POSIX shell. */
static void
shellquote(FILE *f, const char *s)
{
	fputc('\'', f);
	for (; *s; s++)
		if (*s == '\'')
			fputs("'\\''", f);
		else
			fputc((unsigned char)*s, f);
	fputc('\'', f);
}

static void
findself(const char *arg0, char *out, size_t n)
{
	char *path, *copy, *p;

	if (strchr(arg0, '/')) {
		if (realpath(arg0, out))
			return;
		snprintf(out, n, "%s", arg0);
		return;
	}

	path = getenv("PATH");
	copy = path ? strdup(path) : NULL;
	if (copy) {
		char *save = NULL;

		for (p = strtok_r(copy, ":", &save); p;
		     p = strtok_r(NULL, ":", &save)) {
			char candidate[PATH_MAX];

			snprintf(candidate, sizeof candidate, "%s/%s",
			    *p ? p : ".", arg0);
			if (access(candidate, X_OK) == 0) {
				if (!realpath(candidate, out))
					snprintf(out, n, "%s", candidate);
				free(copy);
				return;
			}
		}
		free(copy);
	}
	snprintf(out, n, "%s", arg0);
}

static void
emit_aliases(FILE *f)
{
	fputs(
	    "_vax11_universe()\n"
	    "{\n"
	    "\tcase ${1-} in\n"
	    "\t''|--show|--list|-h|--help)\n"
	    "\t\t\"$VAX11_UNIVERSE_COMMAND\" \"$@\"\n"
	    "\t\treturn $? ;;\n"
	    "\tesac\n"
	    "\t_vax11_code=$(\"$VAX11_UNIVERSE_COMMAND\" --emit \"$@\")"
	    " || return $?\n"
	    "\teval \"$_vax11_code\"\n"
	    "\tunset _vax11_code\n"
	    "}\n"
	    "alias vax11-universe='_vax11_universe'\n"
	    "alias vax11-32v='_vax11_universe 32v'\n"
	    "alias vax11-bsd='_vax11_universe bsd43'\n"
	    "alias vax11-sysv='_vax11_universe svr2'\n",
	    f);
}

static void
emit(FILE *f, const struct universe *u, const char *self)
{
	fputs("if [ -z \"${VAX11_UNIVERSE_BASE_PS1+x}\" ]; then\n"
	      "\tVAX11_UNIVERSE_BASE_PS1=${PS1-}\n"
	      "\texport VAX11_UNIVERSE_BASE_PS1\n"
	      "fi\n", f);
	fputs("VAX11_UNIVERSE=", f);
	shellquote(f, u->name);
	fputs("\nAPSIM_KERNEL=", f);
	shellquote(f, u->apsim);
	fputs("\nVAX11_UNIVERSE_COMMAND=", f);
	shellquote(f, self);
	fputs("\nexport VAX11_UNIVERSE APSIM_KERNEL VAX11_UNIVERSE_COMMAND\n"
	      "PS1=\"[vax11:${VAX11_UNIVERSE}] ${VAX11_UNIVERSE_BASE_PS1}\"\n",
	      f);
	emit_aliases(f);
}

static int
write_rc(FILE *f, const struct universe *u, const char *self, int bash)
{
	if (bash)
		fputs("if [ -f \"$HOME/.bashrc\" ]; then . \"$HOME/.bashrc\"; fi\n",
		    f);
	emit(f, u, self);
	return ferror(f) ? -1 : 0;
}

static int
run_command(const struct universe *u, char **av)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "%s: fork: %s\n", Prog, strerror(errno));
		return 1;
	}
	if (pid == 0) {
		setenv("VAX11_UNIVERSE", u->name, 1);
		setenv("APSIM_KERNEL", u->apsim, 1);
		execvp(av[0], av);
		fprintf(stderr, "%s: %s: %s\n", Prog, av[0], strerror(errno));
		_exit(127);
	}
	if (waitpid(pid, &status, 0) < 0) {
		fprintf(stderr, "%s: wait: %s\n", Prog, strerror(errno));
		return 1;
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

static int
subshell(const struct universe *u, const char *self)
{
	const char *shell = getenv("SHELL");
	const char *base;
	char tmp[] = "/tmp/vax11-universe.XXXXXX";
	char *av[5];
	FILE *f;
	int fd, status, bash;
	pid_t pid;

	if (!shell || !*shell)
		shell = "/bin/sh";
	base = strrchr(shell, '/');
	base = base ? base + 1 : shell;
	bash = !strcmp(base, "bash");

	fd = mkstemp(tmp);
	if (fd < 0) {
		fprintf(stderr, "%s: mkstemp: %s\n", Prog, strerror(errno));
		return 1;
	}
	f = fdopen(fd, "w");
	if (!f) {
		fprintf(stderr, "%s: write %s: %s\n", Prog, tmp, strerror(errno));
		close(fd);
		unlink(tmp);
		return 1;
	}
	if (write_rc(f, u, self, bash) < 0 || fclose(f) != 0) {
		fprintf(stderr, "%s: write %s: %s\n", Prog, tmp, strerror(errno));
		unlink(tmp);
		return 1;
	}

	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "%s: fork: %s\n", Prog, strerror(errno));
		unlink(tmp);
		return 1;
	}
	if (pid == 0) {
		setenv("VAX11_UNIVERSE", u->name, 1);
		setenv("APSIM_KERNEL", u->apsim, 1);
		setenv("VAX11_UNIVERSE_COMMAND", self, 1);
		if (bash) {
			av[0] = (char *)shell;
			av[1] = "--rcfile";
			av[2] = tmp;
			av[3] = "-i";
			av[4] = NULL;
		}
		else {
			setenv("ENV", tmp, 1);
			av[0] = (char *)shell;
			av[1] = "-i";
			av[2] = NULL;
		}
		execv(shell, av);
		fprintf(stderr, "%s: %s: %s\n", Prog, shell, strerror(errno));
		_exit(127);
	}
	if (waitpid(pid, &status, 0) < 0) {
		fprintf(stderr, "%s: wait: %s\n", Prog, strerror(errno));
		unlink(tmp);
		return 1;
	}
	unlink(tmp);
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

int
main(int argc, char **argv)
{
	const struct universe *u;
	char self[PATH_MAX];
	int i;

	findself(argv[0], self, sizeof self);

	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "--show"))) {
		const char *name = getenv("VAX11_UNIVERSE");

		printf("%s\n", name && *name ? name : "unset");
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "--list")) {
		for (u = Universes; u->name; u++)
			printf("%-8s %s\n", u->name, u->description);
		return 0;
	}
	if (argc >= 2 && (!strcmp(argv[1], "-h")
	    || !strcmp(argv[1], "--help"))) {
		usage(stdout);
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "--emit")) {
		u = lookup(argv[2]);
		if (!u) {
			fprintf(stderr, "%s: unknown universe: %s\n", Prog, argv[2]);
			return 2;
		}
		emit(stdout, u, self);
		return 0;
	}

	u = lookup(argv[1]);
	if (!u) {
		fprintf(stderr, "%s: unknown universe: %s\n", Prog, argv[1]);
		usage(stderr);
		return 2;
	}
	for (i = 2; i < argc && strcmp(argv[i], "--"); i++)
		;
	if (i < argc) {
		if (++i == argc) {
			fprintf(stderr, "%s: missing command after --\n", Prog);
			return 2;
		}
		return run_command(u, &argv[i]);
	}
	if (argc != 2) {
		usage(stderr);
		return 2;
	}
	return subshell(u, self);
}
