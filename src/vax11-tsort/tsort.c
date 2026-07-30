/*
 * vax11-tsort -- topological sort, the companion to vax11-lorder.
 *
 * usage: vax11-tsort [file]
 *
 * Input is a sequence of whitespace-separated pairs of tokens; each pair is a
 * directed edge "precedes follows", except an identical pair ("a a"), which
 * merely registers a node -- the convention vax11-lorder uses so an object with
 * no dependencies still reaches the output.  The output is the node names, one
 * per line, in an order consistent with the edges: every node appears before
 * the nodes that depend on it.
 *
 * There is nothing VAX-specific here: tsort is pure text processing.  It is
 * provided so the vax11-lorder | vax11-tsort pipeline that builds archives for
 * the period one-pass linkers is self-contained, without leaning on the host's
 * tsort.  This is a modernised port of the Version 7 tsort (Spencer/McIlroy):
 * the same insertion-order sweep and the same cycle handling -- a cycle is
 * named on stderr and then broken, so a usable order still comes out (libc has
 * cycles, and a period build must not stall on them).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *Prog = "vax11-tsort";

/* A node's life during the sweep: LIVE until emitted (DEAD); ONCE/TWICE are the
 * two marks findloop() uses to walk a cycle. */
enum { DEAD, LIVE, ONCE, TWICE };

struct pred {
	struct node *node;
	struct pred *next;
};

struct node {
	char	    *name;
	struct pred *in;   /* predecessors: nodes that must precede this one */
	int	     live;
	struct node *next; /* insertion-order chain, so output is deterministic */
};

static struct node *Head, *Tail;

static void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p) {
		fprintf(stderr, "%s: out of memory\n", Prog);
		exit(1);
	}

	return p;
}

/* Next whitespace-delimited token, malloc'd, or NULL at end of input.  Grows to
 * fit, so an arbitrarily long label -- "libc.a(some_long_member.o)" -- is read
 * whole rather than truncated as the Version 7 fixed buffer would. */
static char *
token(FILE *f)
{
	int c;
	size_t len = 0, cap = 0;
	char *s = NULL;

	while ((c = getc(f)) != EOF
	       && (c == ' ' || c == '\t' || c == '\n' || c == '\r'
		   || c == '\f' || c == '\v'))
		;

	if (c == EOF)
		return NULL;

	do {
		if (len + 1 >= cap) {
			cap = cap ? cap * 2 : 32;
			s = realloc(s, cap);

			if (!s) {
				fprintf(stderr, "%s: out of memory\n", Prog);
				exit(1);
			}
		}

		s[len++] = (char)c;
		c = getc(f);
	} while (c != EOF && c != ' ' && c != '\t' && c != '\n' && c != '\r'
		 && c != '\f' && c != '\v');

	s[len] = 0;
	return s;
}

/* Find a node by name, or create it at the end of the insertion chain. */
static struct node *
find(const char *s)
{
	struct node *n;

	for (n = Head; n; n = n->next)
		if (!strcmp(n->name, s))
			return n;

	n = xmalloc(sizeof *n);
	n->name = xmalloc(strlen(s) + 1);
	strcpy(n->name, s);
	n->in = NULL;
	n->live = LIVE;
	n->next = NULL;

	if (Tail)
		Tail->next = n;
	else
		Head = n;

	Tail = n;
	return n;
}

/* Does node n still have a predecessor that has not been emitted? */
static int
haspred(const struct node *n)
{
	const struct pred *p;

	for (p = n->in; p; p = p->next)
		if (p->node->live == LIVE)
			return 1;

	return 0;
}

/* Is i already recorded as a predecessor of j?  (Edges are de-duplicated.) */
static int
present(const struct node *i, const struct node *j)
{
	const struct pred *p;

	for (p = j->in; p; p = p->next)
		if (p->node == i)
			return 1;

	return 0;
}

/* Every live node has a live predecessor, so there is a cycle.  Walk it,
 * name it on stderr, and return one of its nodes to emit -- breaking the
 * deadlock so the sweep can continue.  Ported from Version 7's findloop(). */
static struct node *
findloop(void)
{
	struct node *i, *j;
	struct pred *p;

	for (i = Head; i; i = i->next)
		if (i->live == LIVE)
			break;

	fprintf(stderr, "%s: cycle in data:\n", Prog);

	/* follow predecessors, marking ONCE, until we re-enter the cycle */
	while (i->live == LIVE) {
		i->live = ONCE;

		for (p = i->in;; p = p->next) {
			if (!p) {
				fprintf(stderr, "%s: internal error\n", Prog);
				exit(1);
			}

			i = p->node;

			if (i->live != DEAD)
				break;
		}
	}

	/* second pass over just the cycle, naming its nodes */
	while (i->live == ONCE) {
		i->live = TWICE;
		fprintf(stderr, "%s:   %s\n", Prog, i->name);

		for (p = i->in;; p = p->next) {
			if (!p) {
				fprintf(stderr, "%s: internal error\n", Prog);
				exit(1);
			}

			i = p->node;

			if (i->live != DEAD)
				break;
		}
	}

	/* everything not emitted goes back to LIVE for the next sweep */
	for (j = Head; j; j = j->next)
		if (j->live != DEAD)
			j->live = LIVE;

	return i;
}

int
main(int argc, char **argv)
{
	FILE *in = stdin;
	char *a, *b;

	if (argc > 2) {
		fprintf(stderr, "usage: %s [file]\n", Prog);
		return 2;
	}

	if (argc == 2 && strcmp(argv[1], "-")) {
		in = fopen(argv[1], "r");

		if (!in) {
			fprintf(stderr, "%s: %s: cannot open\n", Prog, argv[1]);
			return 1;
		}
	}

	/* read the graph: each pair an edge, an identical pair just a node */
	for (;;) {
		struct node *i, *j;
		struct pred *t;

		a = token(in);

		if (!a)
			break;

		b = token(in);

		if (!b) {
			fprintf(stderr, "%s: odd number of tokens\n", Prog);
			free(a);
			return 1;
		}

		i = find(a);
		j = find(b);
		free(a);
		free(b);

		if (i == j || present(i, j))
			continue; /* a self-pair registers a node; a dup is ignored */

		t = xmalloc(sizeof *t);
		t->node = i;
		t->next = j->in;
		j->in = t;
	}

	/* emit: on each sweep, the first-inserted live node with no live
	 * predecessor; if none but live nodes remain, break a cycle */
	for (;;) {
		struct node *i;
		int any = 0;

		for (i = Head; i; i = i->next)
			if (i->live == LIVE) {
				any = 1;

				if (!haspred(i))
					break;
			}

		if (!any)
			break;

		if (!i)
			i = findloop();

		printf("%s\n", i->name);
		i->live = DEAD;
	}

	return 0; /* a cycle is a warning, not a failure: a usable order is printed */
}
