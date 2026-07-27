struct pt { int x, y; };
union un { int i; char c[4]; double d; };
struct bf { unsigned a:3, b:5; int c; };
struct pt gp = { 1, 2 };
int arr[3][4];
char *sp = "text";
a(p) struct pt *p; { return p->x * p->y; }
b(u) union un *u; { return u->i + u->c[0]; }
c(f) struct bf *f; { f->a = 3; return f->b; }
d() { return arr[1][2]; }
e(p) struct pt p; { return p.x; }
f() { struct pt l; l.x = 1; l.y = 2; return l.x + l.y; }
