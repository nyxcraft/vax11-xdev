/*
 * toolpath.h -- find the rest of the toolchain, without knowing where it is.
 *
 * The Berkeley driver named every pass as an absolute path in pathnames.h:
 * /usr/old/libexec/ccom, /usr/old/bin/as and so on.  That is correct for a
 * system whose compiler IS the system's compiler, and wrong for a cross
 * toolchain that lives in whatever directory it was unpacked into.  So there
 * are no absolute paths here at all -- not even a fallback, because a fallback
 * is just a hardcoded path that waits until the interesting case to be wrong.
 *
 * Three sources, in order:
 *
 *   1. The environment, one variable per pass (VAX11_CPP, VAX11_CCOM,
 *      VAX11_C2, VAX11_AS, VAX11_LD, VAX11_CRT0).  This is what a build system
 *      or a test harness uses, and it overrides everything.
 *
 *   2. VAX11_TOOLDIR, a directory holding the passes.
 *
 *   3. Our own location, which is the normal case.  argv[0] gives it when the
 *      driver was invoked by a path; when it was found on PATH there is no
 *      directory in argv[0], and /proc/self/exe supplies one.  The passes are
 *      siblings in that directory.
 *
 * The pass names are built from OUR OWN, so the driver and the tools it drives
 * stay a matched set: invoked as `vax11-cc' it runs vax11-cpp, vax11-pcc,
 * vax11-c2, vax11-as and vax11-ld; copied to `foo-cc' it runs foo-cpp and the
 * rest.  Everything up to and including the last '-' in our basename is the
 * prefix.  That is how the bsd42 toolchain in the author's tree does it, and
 * it means a second toolchain installed beside this one cannot be reached by
 * accident.
 *
 * The compiler proper is `pcc' here rather than Berkeley's `ccom': that is the
 * name it has in this repository, and naming it anything else would only mean
 * a symlink somewhere.
 */

#ifndef TOOLPATH_H
#define TOOLPATH_H

#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#define TP_MAX 1024

static char Tp_dir[TP_MAX];    /* directory holding the passes, with trailing / */
static char Tp_prefix[64];     /* "vax11-", derived from our own basename */

/* Join a, b and c into freshly allocated storage. */
static char *
tp_cat(const char *a, const char *b, const char *c)
{
	size_t n = strlen(a) + strlen(b) + strlen(c) + 1;
	char *p = malloc(n);

	if (!p)
		return 0;

	strcpy(p, a);
	strcat(p, b);
	strcat(p, c);
	return p;
}

/* Work out where we are and what we are called.  av0 is argv[0]. */
static void
tp_init(const char *av0)
{
	char self[TP_MAX];
	const char *base;
	const char *slash;
	const char *dash;
	char *env;

	/* Resolve to the real executable rather than the name we were invoked
	 * by.  /proc/self/exe follows a symlink to its target, so the install's
	 * plain-name links (cc -> vax11-cc) and its prefixed links both resolve
	 * to the actual binary -- and its sibling passes, its lib/ and its
	 * include/ are then found relative to where it truly lives, however it
	 * was reached (by PATH, or by an explicit path to a link).  A real
	 * *copy* under a new family name is its own /proc/self/exe, so copying
	 * the driver to foo-cc still drives foo-cpp/foo-pcc.  argv[0] is the
	 * fallback for when the kernel cannot tell us (no /proc). */
	{
		ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);

		if (n > 0) {
			self[n] = 0;
			av0 = self;
		}
	}

	slash = strrchr(av0, '/');
	base = slash ? slash + 1 : av0;

	if (slash) {
		size_t n = (size_t)(slash - av0) + 1; /* keep the '/' */

		if (n >= sizeof Tp_dir)
			n = sizeof Tp_dir - 1;

		memcpy(Tp_dir, av0, n);
		Tp_dir[n] = 0;
	}

	/* everything through the last '-' is the family prefix */
	dash = strrchr(base, '-');

	if (dash) {
		size_t n = (size_t)(dash - base) + 1;

		if (n < sizeof Tp_prefix) {
			memcpy(Tp_prefix, base, n);
			Tp_prefix[n] = 0;
		}
	}

	env = getenv("VAX11_TOOLDIR");

	if (env && *env) {
		size_t n = strlen(env);

		if (n >= sizeof Tp_dir - 1)
			n = sizeof Tp_dir - 2;

		memcpy(Tp_dir, env, n);
		Tp_dir[n] = 0;

		if (n && Tp_dir[n - 1] != '/')
			strcat(Tp_dir, "/");
	}
}

/* Resolve one pass: $VAR wins, else <dir><prefix><name>. */
static char *
tp_tool(const char *var, const char *name)
{
	char *env = getenv(var);

	if (env && *env)
		return env;

	return tp_cat(Tp_dir, Tp_prefix, name);
}

/* Resolve a lib-dir artifact (crt0.o, and the -L/-I search roots): $VAR wins,
 * else <dir><sub><name>.  Unlike a pass this carries no family prefix and is
 * not a sibling of the binaries but sits under <dir>lib/ or <dir>include/, the
 * ordinary place for a library and its headers.  A driver installed as
 * <prefix>/share/vax11-xdev/vax11-cc thus finds its crt0.o and libc.a in
 * <prefix>/share/vax11-xdev/lib and its headers in .../include, all relative
 * to itself -- the same self-location the passes use, no compiled-in path. */
static char *
tp_lib(const char *var, const char *sub, const char *name)
{
	char *env = getenv(var);

	if (var && env && *env)
		return env;

	return tp_cat(Tp_dir, sub, name);
}

#endif /* TOOLPATH_H */
