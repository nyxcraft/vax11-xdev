/*
 * pathnames.h -- where a CROSS preprocessor looks for headers.
 *
 * The original names the host's own /usr/include, which is right for a
 * preprocessor running on the machine it compiles for and wrong for this one:
 * preprocessing VAX source against the build machine's headers would pick up
 * the wrong word sizes, the wrong struct layouts and the wrong feature macros,
 * and it would do it silently -- the output is still C, it is just C for
 * another machine.
 *
 * So the default is a target tree under this toolchain's own prefix, and
 * VAX11_INCLUDE overrides it at build time.  -I still works as it always did,
 * and -nostdinc drops the default entirely.
 */
#ifndef VAX11_CPP_PATHNAMES_H
#define VAX11_CPP_PATHNAMES_H

#ifndef VAX11_INCLUDE
#define VAX11_INCLUDE "/usr/local/lib/vax11/include"
#endif

#define _PATH_INCLUDES VAX11_INCLUDE

/* Not from <paths.h>: that is the host's, and this string is opened by the
 * process running here rather than by anything on the target, but naming it
 * ourselves keeps the file self-contained on a host that lacks <paths.h>. */
#ifndef _PATH_DEVNULL
#define _PATH_DEVNULL "/dev/null"
#endif

#endif /* VAX11_CPP_PATHNAMES_H */
