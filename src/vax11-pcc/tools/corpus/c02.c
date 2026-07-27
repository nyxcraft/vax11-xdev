int g1;
extern int printf();
q(n) int n; { if(n<=1) return 1; return n*q(n-1); }
r(a,b,c,d,e) int a,b,c,d,e; { return a+b+c+d+e; }
s(p) int (*p)(); { return (*p)(); }
t() { char *cp; int *ip; cp = "hi"; ip = &g1; return *cp + *ip; }
u(a) int a; { goto out; out: return a; }
v(a) int a; { do { a--; } while(a); return a; }
