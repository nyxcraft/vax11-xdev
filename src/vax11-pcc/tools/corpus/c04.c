float ff; double dd; long ll; unsigned uu; short ss; char cc;
a(x,y) float x,y; { return x+y*2.0; }
b(x) double x; { return x/3.0 - 1.0; }
c(x) long x; { return x % 7; }
d(x) unsigned x; { return x/3; }
e() { ff = 1.5; dd = 2.5e10; ll = 100000L; return 0; }
f(x) double x; { return (int)x; }
g(x) int x; { return (double)x > 0.5; }
h() { return sizeof(double) + sizeof(struct { int a; }); }
