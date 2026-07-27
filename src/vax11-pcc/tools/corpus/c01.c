int g1;
char g2[10];
double g3;
struct s { int a; char b; double c; } g4;
f(a,b) int a,b; { return a+b*2-3; }
g(p) char *p; { return *p; }
h(a) double a; { return a > 1.0; }
i(a,b) int a,b; { int t[4]; t[a] = b; return t[0]; }
j(s) struct s *s; { return s->a + s->b; }
k(a) int a; { switch(a){ case 1: return 2; case 5: return 7; default: return 0; } }
l(a) int a; { int i,r; r=0; while(a-->0) r+=a; for(i=0;i<3;i++) r*=2; return r; }
m(a,b) unsigned a; long b; { return a>>2 | b<<1; }
n() { static int c; return ++c; }
o(a) int a; { return a ? -a : ~a; }
p(x) float x; { return x*2.0; }
