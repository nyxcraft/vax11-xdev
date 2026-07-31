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

#include "universe.h"

struct universe {
	const char *name;
	const char *description;
};

/* the canonical universes and their input aliases, both from the shared table
 * (src/common/universes.tsv).  vax11-universe exports VAX11_UNIVERSE=<name>;
 * vax11-ld and vax11-apsim resolve that same name through the same table. */
static const struct universe Universes[] = {
#define X(n, id, k, f, r, d) { n, d },
	UNIVERSE_TABLE(X)
#undef X
	{ NULL, NULL }
};
static const struct { const char *alias, *canon; } Aliases[] = {
#define X(a, c) { a, c },
	UNIVERSE_ALIASES(X)
#undef X
	{ NULL, NULL }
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
	const char *canon = name;
	int i;

	for (i = 0; Aliases[i].alias; i++)
		if (same(name, Aliases[i].alias)) {
			canon = Aliases[i].canon;
			break;
		}
	for (u = Universes; u->name; u++)
		if (same(canon, u->name))
			return u;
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
	    "\t# Only a bare universe NAME rewrites THIS shell (eval of --emit).\n"
	    "\t# Anything else goes to the binary in a child: a flag (--show,\n"
	    "\t# --list, --emit, ...) and, crucially, the 'NAME -- command'\n"
	    "\t# one-shot, which must run the command with VAX11_UNIVERSE set\n"
	    "\t# WITHOUT touching this shell -- routing it through --emit made\n"
	    "\t# the binary see '--emit NAME -- command' and reject it.\n"
	    "\tcase ${1-} in\n"
	    "\t''|-*)\n"
	    "\t\t\"$VAX11_UNIVERSE_COMMAND\" \"$@\"\n"
	    "\t\treturn $? ;;\n"
	    "\tesac\n"
	    "\tfor _vax11_a in \"$@\"; do\n"
	    "\t\t[ \"$_vax11_a\" = -- ] || continue\n"
	    "\t\tunset _vax11_a\n"
	    "\t\t\"$VAX11_UNIVERSE_COMMAND\" \"$@\"\n"
	    "\t\treturn $?\n"
	    "\tdone\n"
	    "\tunset _vax11_a\n"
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
	fputs("\nVAX11_UNIVERSE_COMMAND=", f);
	shellquote(f, self);
	fputs("\nexport VAX11_UNIVERSE VAX11_UNIVERSE_COMMAND\n"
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
