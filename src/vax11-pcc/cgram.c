# define ASOP 100
# define RELOP 101
# define EQUOP 102
# define DIVOP 103
# define SHIFTOP 104
# define INCOP 105
# define UNOP 106
# define STROP 107
# define LP 108
# define RP 109
# define LC 110
# define RC 111
# define STRUCT 112
# define IF 113
# define ELSE 114
# define SWITCH 115
# define BREAK 116
# define CONTINUE 117
# define WHILE 118
# define DO 119
# define FOR 120
# define DEFAULT 121
# define CASE 122
# define SIZEOF 123
# define ENUM 124
# define SM 125
# define FREE 2
# define STRING 3
# define ICON 4
# define FCON 5
# define DCON 6
# define NAME 7
# define PLUS 12
# define MINUS 15
# define MUL 18
# define INCR 25
# define ASSIGN 27
# define AND 28
# define OR 31
# define ER 33
# define QUEST 50
# define COLON 51
# define ANDAND 52
# define OROR 53
# define NOT 54
# define CALL 55
# define DOT 64
# define STREF 65
# define STASG 66
# define STCALL 68
# define CAST 75
# define LB 76
# define RB 77
# define COMOP 78
# define CM 79
# define FORCE 80
# define GOTO 81
# define CBRANCH 82
# define RETURN 83
# define TYPE 85
# define CLASS 86

# line 96 "cgram.tmp.y"
# include "pass1.h"
#define yyclearin yychar = -1
#define yyerrok yyerrflag = 0
extern int yychar;
extern short yyerrflag;
#ifndef YYMAXDEPTH
#define YYMAXDEPTH 150
#endif
YYSTYPE yylval, yyval;

# line 115 "cgram.tmp.y"
	static int fake = 0;
#ifndef FLEXNAMES
	static char fakename[NCHNAM+1];
#else
	static char fakename[24];
#endif
	static int nsizeof = 0;
# define YYERRCODE 256

# line 882 "cgram.tmp.y"


NODE *
mkty( t, d, s ) unsigned t; {
	return( block( TYPE, NIL, NIL, t, d, s ) );
	}

NODE *
bdty( op, p, v ) NODE *p; {
	register NODE *q;

	q = block( op, p, NIL, INT, 0, INT );

	switch( op ){

	case UNARY MUL:
	case UNARY CALL:
		break;

	case LB:
		q->in.right = bcon(v);
		break;

	case NAME:
		q->tn.rval = v;
		break;

	default:
		cerror( "bad bdty" );
		}

	return( q );
	}

dstash( n ){ /* put n into the dimension table */
	if( curdim >= DIMTABSZ-1 ){
		cerror( "dimension table overflow");
		}
	dimtab[ curdim++ ] = n;
	}

savebc() {
	if( psavbc > & asavbc[BCSZ-4 ] ){
		cerror( "whiles, fors, etc. too deeply nested");
		}
	*psavbc++ = brklab;
	*psavbc++ = contlab;
	*psavbc++ = flostat;
	*psavbc++ = swx;
	flostat = 0;
	}

resetbc(mask){

	swx = *--psavbc;
	flostat = *--psavbc | (flostat&mask);
	contlab = *--psavbc;
	brklab = *--psavbc;

	}

addcase(p) NODE *p; { /* add case to switch */

	p = optim( p );  /* change enum to ints */
	if( p->in.op != ICON || p->tn.rval != NONAME ){
		uerror( "non-constant case expression");
		return;
		}
	if( swp == swtab ){
		uerror( "case not in switch");
		return;
		}
	if( swp >= &swtab[SWITSZ] ){
		cerror( "switch table overflow");
		}
	swp->sval = p->tn.lval;
	deflab( swp->slab = getlab() );
	++swp;
	tfree(p);
	}

adddef(){ /* add default case to switch */
	if( swtab[swx].slab >= 0 ){
		uerror( "duplicate default in switch");
		return;
		}
	if( swp == swtab ){
		uerror( "default not inside switch");
		return;
		}
	deflab( swtab[swx].slab = getlab() );
	}

swstart(){
	/* begin a switch block */
	if( swp >= &swtab[SWITSZ] ){
		cerror( "switch table overflow");
		}
	swx = swp - swtab;
	swp->slab = -1;
	++swp;
	}

swend(){ /* end a switch block */

	register struct sw *swbeg, *p, *q, *r, *r1;
	CONSZ temp;
	int tempi;

	swbeg = &swtab[swx+1];

	/* sort */

	r1 = swbeg;
	r = swp-1;

	while( swbeg < r ){
		/* bubble largest to end */
		for( q=swbeg; q<r; ++q ){
			if( q->sval > (q+1)->sval ){
				/* swap */
				r1 = q+1;
				temp = q->sval;
				q->sval = r1->sval;
				r1->sval = temp;
				tempi = q->slab;
				q->slab = r1->slab;
				r1->slab = tempi;
				}
			}
		r = r1;
		r1 = swbeg;
		}

	/* it is now sorted */

	for( p = swbeg+1; p<swp; ++p ){
		if( p->sval == (p-1)->sval ){
			uerror( "duplicate case in switch, %d", p->sval );
			return;
			}
		}

	genswitch( swbeg-1, swp-swbeg );
	swp = swbeg-1;
	}
short yyexca[] ={
-1, 1,
	0, -1,
	108, 23,
	125, 23,
	7, 23,
	18, 23,
	-2, 0,
-1, 19,
	125, 82,
	79, 82,
	-2, 7,
-1, 24,
	27, 79,
	-2, 81,
-1, 26,
	27, 80,
	-2, 85,
-1, 32,
	110, 46,
	-2, 44,
-1, 34,
	110, 38,
	-2, 36,
-1, 111,
	112, 18,
	124, 18,
	85, 18,
	86, 18,
	-2, 13,
-1, 282,
	112, 16,
	124, 16,
	85, 16,
	86, 16,
	-2, 14,
-1, 299,
	112, 17,
	124, 17,
	85, 17,
	86, 17,
	-2, 15,
	};
# define YYNPROD 188
# define YYLAST 1292
short yyact[]={

 213,  24, 264,  27,  10,   9,  46,  66,  27, 211,
  77,  18, 202,  95,  21, 168,  27,  10,   9,  21,
   6, 149, 100,  40,  42, 133, 134,  21, 273, 112,
  36,  14, 313, 312,  27, 158,  36,  27, 306,  10,
   9, 293, 272,  16,  14,  21, 268,  98,  21, 267,
 166,  75,  96,  93, 290, 289,  16,  74,  19,  97,
  98, 285,  33, 204, 246,   8,  14, 204, 114, 161,
 156,  31, 308,  28,  41,  43, 299, 135,  16, 291,
 250, 209,  35,  39, 109, 150, 154, 200,  94, 142,
 143, 144, 145, 146, 147,  53,  27,  57,  90,  87,
  88,  89,  86, 279,  22, 302, 160,  21,  45,  22,
 163,  97, 139,  49, 104,  38,  69,  22, 170, 171,
 172, 174, 176, 178, 180, 182, 183, 185, 187, 189,
 190, 191, 192, 193, 165,  22, 159, 135,  22, 252,
 197, 138,  10, 140, 141,  48,  68, 205,  72, 150,
 151,  64, 282, 203, 253,  17, 194, 203, 301,  57,
 155,  49, 196, 278, 277,  71, 276, 208, 275,  14,
 199, 123, 288, 155, 237, 110, 238, 206, 239,  52,
 240,  16, 241, 210,   9, 242,  54, 243,   4, 244,
 236,  59,  30,  48, 195,  70, 135,  22, 164, 120,
  82,  81, 121,  84,  39, 123, 256, 120, 158,  97,
 121, 251,  49, 123, 151, 300, 254, 255,  91, 248,
 265, 257, 247, 125, 270, 260, 261, 262, 263, 101,
 266,  56, 286, 116, 113, 280,  38, 274,  90,  87,
  88,  89, 233,  73,  48,  65, 284, 252, 283, 214,
  80, 281,  99,  78, 102,  47, 119,  26,  51,   7,
 287, 251,  20,  79, 271,  99, 198,  60,  29,  90,
  87,  88,  89, 233, 115,  34, 294, 295, 265, 297,
 296,  80,  32,  26,  78,  83,  26,  67, 117, 104,
 119, 122, 227, 162,  79, 111, 117, 124, 119, 122,
 108, 303, 120, 309, 107, 121, 136, 265, 123, 310,
  50, 120,  25, 105, 121,  61, 224, 123, 223,  90,
  87,  88,  89, 233, 103, 157,  44, 125, 207,  92,
 126,  80, 127,  55,  78,  58, 120, 169, 167, 121,
  82,  81, 123,  84,  79, 112, 258, 224, 228, 223,
 232, 221, 222, 229, 230, 231, 235, 234,  91, 120,
 225, 106, 121,  63,  62, 123,  37,   3,   2, 153,
  85,  82,  81,  11,  84, 125, 112, 212,  12, 228,
 127, 232, 221, 222, 229, 230, 231, 235, 234,  91,
   5, 225,  23, 119, 122,  13,  15, 224, 220, 223,
 117, 124, 119, 122, 120, 218, 219, 121, 217, 215,
 123, 216,   1,   0,   0,   0,   0,   0,   0, 132,
 125,  82,  81, 126,  84, 127, 112, 119,   0, 228,
   0, 232, 221, 222, 229, 230, 231, 235, 234,  91,
 120, 225, 130, 121, 128, 129, 123,   0, 117, 124,
 119, 122,   0,   0,   0, 132, 125,   0,   0, 126,
   0, 127,  90,  87,  88,  89,  86,   0,   0,   0,
 120, 118,   0, 121,  80,   0, 123,  78, 130,   0,
 128, 129,   0,   0,   0,   0,   0,  79,   0,   0,
   0, 226, 131, 117, 124, 119, 122,   0,  90,  87,
  88,  89,  86,   0,   0,   0,   0, 118,   0,   0,
  80,   0,   0,  78,   0,   0,   0, 292,   0,   0,
   0,   0, 226,  79,   0,   0,   0,   0, 131, 117,
 124, 119, 122,  90,  87,  88,  89,  86,   0,   0,
   0,   0,   0,   0,  10,  80,   0,   0,  78,   0,
   0,   0,   0, 259,   0,   0,   0,   0,  79, 117,
 124, 119, 122,   0,  82,  81,   0,  84,   0,   0,
   0,  14, 226,  90,  87,  88,  89,  86,   0,   0,
   0,   0,  91,  16,   0,  80,   0,   0,  78,   0,
   0,   0,  90,  87,  88,  89,  86, 188,  79,   0,
  82,  81,   0,  84,  80,   0,   0,  78,   0,   0,
   0,   0,   0,   0,   0,   0, 186,  79,  91,   0,
 269,   0,  90,  87,  88,  89,  86,  90,  87,  88,
  89,  86,   0,   0,  80,  82,  81,  78,  84,  80,
 137,   0,  78,   0,   0,   0, 184,  79,   0,   0,
   0, 181,  79,  91,   0,  90,  87,  88,  89,  86,
   0,   0,  90,  87,  88,  89,  86,  80,   0,   0,
  78,   0,   0,   0,  80,  82,  81,  78,  84, 179,
  79,   0,   0,   0,   0,   0, 177,  79,   0,   0,
   0,   0,   0,  91,  82,  81,   0,  84,  90,  87,
  88,  89,  86,  90,  87,  88,  89,  86,   0,   0,
  80,   0,  91,  78,   0,  80,   0,   0,  78,   0,
   0,   0, 175,  79,  82,  81,   0,  84,  79,  82,
  81,   0,  84,   0,   0,   0,   0,  90,  87,  88,
  89,  86,  91,   0,   0,   0,   0,  91,   0,  80,
   0,   0,  78,   0,   0,   0,   0,  82,  81,   0,
  84, 173,  79,   0,  82,  81,   0,  84,  90,  87,
  88,  89,  86,   0,   0,  91,   0,   0,   0,   0,
  80,   0,  91,  78,   0,   0,   0,  90,  87,  88,
  89,  86,   0,  79,   0,   0,   0,   0,   0,  80,
  82,  81,  78,  84,   0,  82,  81,   0,  84, 152,
   0,   0,  79,  90,  87,  88,  89,  86,  91,   0,
   0,   0,   0,  91,   0,  80,   0,   0,  78,   0,
   0,   0,   0,   0,   0,   0,   0,   0,  79,  82,
  81,   0,  84,   0,   0,   0, 120,   0,   0, 121,
   0,   0, 123,   0,   0,   0,   0,  91,   0,   0,
   0, 132, 125,   0,   0, 126,   0, 127,   0,   0,
  82,  81,   0,  84,   0,  76,   0,   0,   0, 120,
   0,   0, 121,   0, 130, 123, 128, 129,  91,  82,
  81,   0,  84,   0, 132, 125,   0,   0, 126,   0,
 127,   0,   0,   0,   0,   0,   0,  91,   0,   0,
   0,   0,   0, 118,   0,  82,  81, 130, 148, 128,
 129,   0,   0,   0,   0,   0,   0,   0,   0,   0,
   0,   0,   0,  91, 131, 117, 124, 119, 122, 120,
   0,   0, 121, 311,   0, 123, 118,   0,   0,   0,
   0,   0,   0,   0, 132, 125,   0,   0, 126,   0,
 127,   0,   0,   0,   0,   0,   0, 131, 117, 124,
 119, 122, 120,   0,   0, 121, 307, 130, 123, 128,
 129,   0,   0, 120,   0,   0, 121, 132, 125, 123,
   0, 126,   0, 127,   0,   0,   0,   0, 132, 125,
   0,   0, 126,   0, 127,   0, 118,   0,   0,   0,
 130,   0, 128, 129,   0,   0,   0,   0,   0,   0,
   0, 130,   0, 128, 129,   0,   0, 131, 117, 124,
 119, 122,   0,   0,   0,   0, 305,   0, 120, 118,
   0, 121,   0,   0, 123,   0,   0,   0,   0,   0,
 118,   0,   0, 132, 125,   0,   0, 126,   0, 127,
 131, 117, 124, 119, 122,   0,   0,   0,   0, 304,
   0, 131, 117, 124, 119, 122, 130, 298, 128, 129,
 201, 120,   0,   0, 121,   0,   0, 123,   0,   0,
   0,   0,   0,   0,   0, 120, 132, 125, 121,   0,
 126, 123, 127,   0,   0, 118,   0,   0,   0,   0,
 132, 125,   0,   0, 126,   0, 127,   0,   0, 130,
   0, 128, 129,   0,   0,   0, 131, 117, 124, 119,
 122,   0,   0, 130, 245, 128, 129, 120,   0,   0,
 121,   0,   0, 123,   0,   0, 249,   0, 118,   0,
   0,   0, 132, 125,   0,   0, 126,   0, 127,   0,
   0,   0, 118,   0,   0,   0,   0,   0,   0, 131,
 117, 124, 119, 122,   0, 130, 120, 128, 129, 121,
   0,   0, 123, 131, 117, 124, 119, 122,   0,   0,
 120, 132, 125, 121,   0, 126, 123, 127,   0, 120,
   0,   0, 121,   0, 118, 123, 125,   0,   0, 126,
   0, 127,   0,   0, 130, 125, 128, 129, 126,   0,
 127,   0,   0,   0,   0, 131, 117, 124, 119, 122,
 128,   0,   0,   0,   0,   0,   0, 130,   0, 128,
 129,   0,   0,   0,   0,   0,   0,   0,   0,   0,
   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
   0,   0,   0,   0, 131, 117, 124, 119, 122,   0,
   0,   0,   0,   0,   0,   0,   0,   0,   0, 117,
 124, 119, 122,   0,   0,   0,   0,   0, 117, 124,
 119, 122 };
short yypact[]={

-1000, -68,-1000,-1000,-1000,  30,-1000,  57,  98,-1000,
 107,-1000,-1000, -39, 275, -48, 268,-1000, -43, 128,
-1000,  89,  89,  -1, 136, 231,-1000,  71,-1000,  57,
 101,  57,-1000, 260,-1000,-1000,-1000,-1000,  42, 168,
 136, 128,  37,   7,  86,-1000,-1000,-1000,  39, 166,
 765,-1000,-1000,-1000,-1000, -72,-1000,  -4, 150,-1000,
 227,   1,-1000, -81,-1000,-1000, 157, 784,-1000,-1000,
-1000, 267,-1000,-1000, 156,1164, 530,  36, 784, 784,
 784, 784, 784, 810, 459, 700,  65,-1000,-1000,-1000,
-1000,-1000, -41,  57, 129,-1000, 128,  85,-1000,-1000,
 -42, 260,-1000,-1000, 128,-1000,-1000,-1000,-1000,   9,
 -75,-1000,-1000,-1000,1164,-1000,-1000, 784, 784, 734,
 695, 659, 652, 624, 784, 619, 589, 570, 784, 784,
 784, 784, 784, 115,-1000,1164, 530,-1000,-1000, 784,
 259,-1000,  36,  36,  36,  36,  36,  36, 459, -22,
 971,  49,-1000,  68,1164,-1000,-1000,-1000,-1000,-1000,
-1000,-1000,-1000,-1000, -44,-1000,-1000,-1000, 266, -46,
 290,1164,-1000, 784, 153, 784, 153, 784, 324, 784,
-1000, 784, 187, 458, 784, 347, 784, 195, 784, 299,
1178,1083,1164,1164, -47, 530, 115,1069,-1000, -29,
 784,-1000, 171,  45,  49, 784,-1000,  -4,-1000,-1000,
 235,-1000,-1000, 428,-1000, 316, 316, 316, 316, 784,
 316, -76, -79, 495, 257,-1000, -83, 316,  60,  58,
-1000,  56,  55,  52, 784, 200,  27,1164,1164,1164,
1164,1164,1164,1164,1164, 784,-1000,-1000, -50,-1000,
  95,  36, 155,-1000,  63, 171,1164,-1000,-1000,-1000,
 -59,-1000,-1000, -64, -30,1125,-1000,-1000,-1000,-1000,
 392, -84,-1000,-1000,-1000, 784, 784, 784, 784,-1000,
1026,-1000,-1000, -49,1187,-1000,-1000, 138,  50,-1000,
  -3, 316,-1000,-1000, 960, 927, -87, 867,-1000,-1000,
-1000, -37, 784,-1000,-1000,-1000, 784,-1000,-1000, 834,
 -92, -93,-1000,-1000 };
short yypgo[]={

   0, 412,   7, 411, 409, 408, 406, 405, 398, 396,
 395, 392,   0,   2,  10,  20, 390,  65, 378, 373,
  21,  12, 370,  13,  52,   1, 369, 368, 367,  11,
 366, 364, 363, 249, 361,  15,   9, 338, 337,  88,
 259, 335,  22, 191, 333, 329, 231, 328, 326, 262,
 315, 312, 310,  25,  26, 306, 304, 300, 295, 292,
 287, 285 };
short yyr1[]={

   0,   1,   1,  27,  27,  28,  28,  30,  28,  31,
  32,  32,  35,  35,  37,  37,  38,  38,  38,  34,
  34,  34,  16,  16,  15,  15,  15,  15,  15,  40,
  17,  17,  17,  17,  17,  18,  18,   9,   9,  41,
  41,  43,  43,  19,  19,  10,  10,  44,  44,  46,
  46,  39,  47,  39,  23,  23,  23,  23,  23,  25,
  25,  25,  25,  25,  25,  24,  24,  24,  24,  24,
  24,  24,  11,  48,  48,  48,  29,  50,  29,  51,
  51,  49,  49,  49,  49,  49,  53,  53,  54,  54,
  42,  42,  45,  45,  52,  55,  33,  33,  56,  57,
  58,  36,  36,  36,  36,  36,  36,  36,  36,  36,
  36,  36,  36,  36,  36,  36,  36,  36,  59,  59,
  59,   7,   4,   3,   5,   6,   8,  60,   2,  13,
  13,  26,  26,  12,  12,  12,  12,  12,  12,  12,
  12,  12,  12,  12,  12,  12,  12,  12,  12,  12,
  12,  12,  12,  12,  12,  12,  12,  12,  14,  14,
  14,  14,  14,  14,  14,  14,  14,  14,  14,  14,
  14,  14,  14,  14,  14,  14,  14,  20,  61,  21,
  21,  21,  21,  21,  21,  21,  22,  22 };
short yyr2[]={

   0,   2,   0,   1,   1,   2,   3,   0,   4,   2,
   2,   0,   2,   0,   3,   4,   3,   4,   0,   3,
   2,   2,   1,   0,   2,   2,   1,   1,   3,   1,
   1,   2,   3,   1,   1,   5,   2,   1,   2,   1,
   3,   1,   3,   5,   2,   1,   2,   1,   3,   2,
   1,   1,   0,   4,   1,   1,   3,   2,   1,   2,
   3,   3,   4,   1,   3,   2,   3,   3,   4,   3,
   3,   2,   2,   1,   3,   1,   1,   0,   4,   1,
   1,   1,   1,   3,   6,   1,   1,   3,   1,   4,
   0,   1,   0,   1,   1,   1,   1,   1,   4,   3,
   1,   2,   1,   2,   2,   2,   7,   4,   2,   2,
   2,   2,   3,   3,   1,   2,   2,   2,   2,   3,
   2,   1,   4,   3,   4,   6,   4,   0,   2,   1,
   0,   1,   3,   3,   3,   3,   3,   3,   3,   3,
   3,   3,   3,   3,   3,   3,   4,   4,   4,   4,
   4,   4,   4,   4,   5,   3,   3,   1,   2,   2,
   2,   2,   2,   2,   2,   4,   4,   4,   2,   3,
   3,   1,   1,   1,   1,   1,   3,   2,   1,   0,
   2,   5,   2,   3,   4,   3,   2,   2 };
short yychk[]={

-1000,  -1, -27, -28, 256, -16, -15, -40, -17,  86,
  85, -19, -18, -10, 112,  -9, 124, 125, -29, -24,
 -49,  18, 108, -11, -25, -51, 256,   7, -17, -40,
  85, 110,   7, 110,   7, 125,  79, -30, 108,  76,
 -25, -24, -25, -24, -48, 109,   7, 256, 108,  76,
 -52,  27, 108, -17,  85, -44, -46, -17, -41, -43,
   7, -50, -31, -32, 109,  77,  -2, -60, 109, 109,
 109,  79, 109,  77,  -2, -12, 110, -14,  18,  28,
  15, 106, 105, -61, 108, -22,   7,   4,   5,   6,
   3, 123, -45, 125, -39, -23, -24, -25,  51, 256,
 -42,  79,  27, -49, -24, -33, -34, -56, -57, -15,
 256, -58, 110,  77, -12,   7,  77, 101,  79, 103,
  12,  15, 104,  18, 102,  28,  31,  33,  52,  53,
  50, 100,  27, -53, -54, -12, -55, 110, 105,  76,
 107, 108, -14, -14, -14, -14, -14, -14, 108, -20,
 -12, -17, 109, -26, -12, 108, 111, -46,  79,  51,
  -2, 111, -43,  -2, -39, 125, 125, -37, -35, -38,
 -12, -12, -12,  27, -12,  27, -12,  27, -12,  27,
 -12,  27, -12, -12,  27, -12,  27, -12,  27, -12,
 -12, -12, -12, -12, -42,  79, -53, -12,   7, -20,
 109, 109, -21, 108,  18,  79, 109, -47,  -2, 125,
 -35, -36, 111, -12, -33,  -4,  -3,  -5,  -7,  -6,
  -8, 116, 117,  83,  81, 125, 256, -59, 113, 118,
 119, 120, 115,   7, 122, 121, -15, -12, -12, -12,
 -12, -12, -12, -12, -12,  51, 111, -54, -42,  77,
 109, -14,  76, 109, -21, -21, -12, -23, 111, 125,
 -36, -36, -36, -36, -13, -12, -36, 125, 125, 125,
 -12,   7, 125, 111, -36, 108, 108, 108, 108,  51,
 -12,  51, 125, -29, -12, 111,  77,  -2, 109, 114,
 118, 109, 125, 125, -12, -12, -13, -12,  51, 125,
  77, 108, 108, -36, 109, 109, 125, 109, 109, -12,
 -13, 109, 125, 125 };
short yydef[]={

   2,  -2,   1,   3,   4,   0,  22,  26,  27,  29,
  30,  33,  34,   0,  45,   0,  37,   5,   0,  -2,
  76,   0,   0,   0,  -2,   0,  -2,  63,  24,  25,
  31,   0,  -2,   0,  -2,   6,  77,  11,   0, 127,
  59,  65,   0,   0,   0,  71,  73,  75,   0, 127,
   0,  94,  72,  28,  32,  92,  47,  50,  90,  39,
  41,   0,   8,   0,  66,  67,   0,   0,  64,  69,
  70,   0,  60,  61,   0,  83,   0, 157,   0,   0,
   0,   0,   0,   0,   0,   0, 171, 172, 173, 174,
 175, 178,   0,  93,  49,  51,  54,  55, 127,  58,
   0,  91, 127,  78,  82,   9,  10,  96,  97,   0,
   0,  -2, 100,  68, 128,  74,  62,   0,   0,   0,
   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
   0,   0,   0,  90,  86,  88,   0,  95, 158,   0,
   0, 187, 159, 160, 161, 162, 163, 164,   0,   0,
   0, 179, 168,   0, 131, 186,  43,  48,  52, 127,
  57,  35,  40,  42,   0,  20,  21,  13,   0,   0,
 133, 134, 135,   0, 136,   0, 137,   0, 138,   0,
 139,   0, 140, 141,   0, 142,   0, 143,   0, 144,
 145,   0, 155, 156,   0,  91,  90,   0, 170,   0,
   0, 176, 177, 179, 179,   0, 169,   0,  56,  19,
   0,  12,  99,   0, 102,   0,   0,   0,   0, 130,
   0,   0,   0,   0,   0, 114,   0,   0,   0,   0,
 121,   0,   0, 171,   0,   0,   0, 147, 148, 149,
 150, 146, 151, 152, 153,   0,  84,  87,   0, 167,
 166, 165, 127, 180,   0, 182, 132,  53,  98, 101,
 103, 104, 105,   0,   0, 129, 108, 109, 110, 111,
   0,   0, 115, 116, 117,   0,   0, 130,   0, 118,
   0, 120,  -2,   0, 154,  89, 183,   0, 185, 123,
   0,   0, 112, 113,   0,   0,   0,   0, 119,  -2,
 184,   0,   0, 107, 122, 124, 130, 126, 181,   0,
   0,   0, 125, 106 };
#ifndef lint
static char yaccpar_sccsid[] = "@(#)yaccpar	4.1	(Berkeley)	2/11/83";
#endif not lint

#
# define YYFLAG -1000
# define YYERROR goto yyerrlab
# define YYACCEPT return(0)
# define YYABORT return(1)

/*	parser for yacc output	*/

#ifdef YYDEBUG
int yydebug = 0; /* 1 for debugging */
#endif
YYSTYPE yyv[YYMAXDEPTH]; /* where the values are stored */
int yychar = -1; /* current input token number */
int yynerrs = 0;  /* number of errors */
short yyerrflag = 0;  /* error recovery flag */

yyparse() {

	short yys[YYMAXDEPTH];
	short yyj, yym;
	register YYSTYPE *yypvt;
	register short yystate, *yyps, yyn;
	register YYSTYPE *yypv;
	register short *yyxi;

	yystate = 0;
	yychar = -1;
	yynerrs = 0;
	yyerrflag = 0;
	yyps= &yys[-1];
	yypv= &yyv[-1];

 yystack:    /* put a state and value onto the stack */

#ifdef YYDEBUG
	if( yydebug  ) printf( "state %d, char 0%o\n", yystate, yychar );
#endif
		if( ++yyps> &yys[YYMAXDEPTH] ) { yyerror( "yacc stack overflow" ); return(1); }
		*yyps = yystate;
		++yypv;
		*yypv = yyval;

 yynewstate:

	yyn = yypact[yystate];

	if( yyn<= YYFLAG ) goto yydefault; /* simple state */

	if( yychar<0 ) if( (yychar=yylex())<0 ) yychar=0;
	if( (yyn += yychar)<0 || yyn >= YYLAST ) goto yydefault;

	if( yychk[ yyn=yyact[ yyn ] ] == yychar ){ /* valid shift */
		yychar = -1;
		yyval = yylval;
		yystate = yyn;
		if( yyerrflag > 0 ) --yyerrflag;
		goto yystack;
		}

 yydefault:
	/* default state action */

	if( (yyn=yydef[yystate]) == -2 ) {
		if( yychar<0 ) if( (yychar=yylex())<0 ) yychar = 0;
		/* look through exception table */

		for( yyxi=yyexca; (*yyxi!= (-1)) || (yyxi[1]!=yystate) ; yyxi += 2 ) ; /* VOID */

		while( *(yyxi+=2) >= 0 ){
			if( *yyxi == yychar ) break;
			}
		if( (yyn = yyxi[1]) < 0 ) return(0);   /* accept */
		}

	if( yyn == 0 ){ /* error */
		/* error ... attempt to resume parsing */

		switch( yyerrflag ){

		case 0:   /* brand new error */

			yyerror( "syntax error" );
		yyerrlab:
			++yynerrs;

		case 1:
		case 2: /* incompletely recovered error ... try again */

			yyerrflag = 3;

			/* find a state where "error" is a legal shift action */

			while ( yyps >= yys ) {
			   yyn = yypact[*yyps] + YYERRCODE;
			   if( yyn>= 0 && yyn < YYLAST && yychk[yyact[yyn]] == YYERRCODE ){
			      yystate = yyact[yyn];  /* simulate a shift of "error" */
			      goto yystack;
			      }
			   yyn = yypact[*yyps];

			   /* the current yyps has no shift onn "error", pop stack */

#ifdef YYDEBUG
			   if( yydebug ) printf( "error recovery pops state %d, uncovers %d\n", *yyps, yyps[-1] );
#endif
			   --yyps;
			   --yypv;
			   }

			/* there is no state on the stack with an error shift ... abort */

	yyabort:
			return(1);


		case 3:  /* no shift yet; clobber input char */

#ifdef YYDEBUG
			if( yydebug ) printf( "error recovery discards char %d\n", yychar );
#endif

			if( yychar == 0 ) goto yyabort; /* don't discard EOF, quit */
			yychar = -1;
			goto yynewstate;   /* try again in the same state */

			}

		}

	/* reduction by production yyn */

#ifdef YYDEBUG
		if( yydebug ) printf("reduce %d\n",yyn);
#endif
		yyps -= yyr2[yyn];
		yypvt = yypv;
		yypv -= yyr2[yyn];
		yyval = yypv[1];
		yym=yyn;
			/* consult goto table to find next state */
		yyn = yyr1[yyn];
		yyj = yypgo[yyn] + *yyps + 1;
		if( yyj>=YYLAST || yychk[ yystate = yyact[yyj] ] != -yyn ) yystate = yyact[yypgo[yyn]];
		switch(yym){
			
case 2:
# line 126 "cgram.tmp.y"
ftnend(); break;
case 3:
# line 129 "cgram.tmp.y"
{ curclass = SNULL;  blevel = 0; } break;
case 4:
# line 131 "cgram.tmp.y"
{ curclass = SNULL;  blevel = 0; } break;
case 5:
# line 135 "cgram.tmp.y"
{  yypvt[-1].nodep->in.op = FREE; } break;
case 6:
# line 137 "cgram.tmp.y"
{  yypvt[-2].nodep->in.op = FREE; } break;
case 7:
# line 138 "cgram.tmp.y"
{
				defid( tymerge(yypvt[-1].nodep,yypvt[-0].nodep), curclass==STATIC?STATIC:EXTDEF );
#ifndef LINT
				if( nerrors == 0 )
					pfstab(stab[yypvt[-0].nodep->tn.rval].sname);
#endif
				} break;
case 8:
# line 145 "cgram.tmp.y"
{  
			    if( blevel ) cerror( "function level error" );
			    if( reached ) retstat |= NRETVAL; 
			    yypvt[-3].nodep->in.op = FREE;
			    ftnend();
			    } break;
case 11:
# line 156 "cgram.tmp.y"
{  blevel = 1; } break;
case 13:
# line 161 "cgram.tmp.y"
{  bccode();
			    (void) locctr(PROG);
			    } break;
case 14:
# line 167 "cgram.tmp.y"
{  yypvt[-1].nodep->in.op = FREE; 
#ifndef LINT
			    if( nerrors == 0 ) plcstab(blevel);
#endif
			    } break;
case 15:
# line 173 "cgram.tmp.y"
{  yypvt[-2].nodep->in.op = FREE; 
#ifndef LINT
			    if( nerrors == 0 ) plcstab(blevel);
#endif
			    } break;
case 16:
# line 181 "cgram.tmp.y"
{  yypvt[-1].nodep->in.op = FREE; } break;
case 17:
# line 183 "cgram.tmp.y"
{  yypvt[-2].nodep->in.op = FREE; } break;
case 19:
# line 187 "cgram.tmp.y"
{ curclass = SNULL;  yypvt[-2].nodep->in.op = FREE; } break;
case 20:
# line 189 "cgram.tmp.y"
{ curclass = SNULL;  yypvt[-1].nodep->in.op = FREE; } break;
case 21:
# line 191 "cgram.tmp.y"
{  curclass = SNULL; } break;
case 23:
# line 195 "cgram.tmp.y"
{  yyval.nodep = mkty(INT,0,INT);  curclass = SNULL; } break;
case 24:
# line 198 "cgram.tmp.y"
{  yyval.nodep = yypvt[-0].nodep; } break;
case 26:
# line 201 "cgram.tmp.y"
{  yyval.nodep = mkty(INT,0,INT); } break;
case 27:
# line 203 "cgram.tmp.y"
{ curclass = SNULL ; } break;
case 28:
# line 205 "cgram.tmp.y"
{  yypvt[-2].nodep->in.type = types( yypvt[-2].nodep->in.type, yypvt[-0].nodep->in.type, UNDEF );
			    yypvt[-0].nodep->in.op = FREE;
			    } break;
case 29:
# line 212 "cgram.tmp.y"
{  curclass = yypvt[-0].intval; } break;
case 31:
# line 217 "cgram.tmp.y"
{  yypvt[-1].nodep->in.type = types( yypvt[-1].nodep->in.type, yypvt[-0].nodep->in.type, UNDEF );
			    yypvt[-0].nodep->in.op = FREE;
			    } break;
case 32:
# line 221 "cgram.tmp.y"
{  yypvt[-2].nodep->in.type = types( yypvt[-2].nodep->in.type, yypvt[-1].nodep->in.type, yypvt[-0].nodep->in.type );
			    yypvt[-1].nodep->in.op = yypvt[-0].nodep->in.op = FREE;
			    } break;
case 35:
# line 229 "cgram.tmp.y"
{ yyval.nodep = dclstruct(yypvt[-4].intval); } break;
case 36:
# line 231 "cgram.tmp.y"
{  yyval.nodep = rstruct(yypvt[-0].intval,0);  stwart = instruct; } break;
case 37:
# line 235 "cgram.tmp.y"
{  yyval.intval = bstruct(-1,0); stwart = SEENAME; } break;
case 38:
# line 237 "cgram.tmp.y"
{  yyval.intval = bstruct(yypvt[-0].intval,0); stwart = SEENAME; } break;
case 41:
# line 245 "cgram.tmp.y"
{  moedef( yypvt[-0].intval ); } break;
case 42:
# line 247 "cgram.tmp.y"
{  strucoff = yypvt[-0].intval;  moedef( yypvt[-2].intval ); } break;
case 43:
# line 251 "cgram.tmp.y"
{ yyval.nodep = dclstruct(yypvt[-4].intval);  } break;
case 44:
# line 253 "cgram.tmp.y"
{  yyval.nodep = rstruct(yypvt[-0].intval,yypvt[-1].intval); } break;
case 45:
# line 257 "cgram.tmp.y"
{  yyval.intval = bstruct(-1,yypvt[-0].intval);  stwart=0; } break;
case 46:
# line 259 "cgram.tmp.y"
{  yyval.intval = bstruct(yypvt[-0].intval,yypvt[-1].intval);  stwart=0;  } break;
case 49:
# line 267 "cgram.tmp.y"
{ curclass = SNULL;  stwart=0; yypvt[-1].nodep->in.op = FREE; } break;
case 50:
# line 269 "cgram.tmp.y"
{  if( curclass != MOU ){
				curclass = SNULL;
				}
			    else {
				sprintf( fakename, "$%dFAKE", fake++ );
#ifdef FLEXNAMES
				/* No need to hash this, we won't look it up */
				defid( tymerge(yypvt[-0].nodep, bdty(NAME,NIL,lookup( savestr(fakename), SMOS ))), curclass );
#else
				defid( tymerge(yypvt[-0].nodep, bdty(NAME,NIL,lookup( fakename, SMOS ))), curclass );
#endif
				werror("structure typed union member must be named");
				}
			    stwart = 0;
			    yypvt[-0].nodep->in.op = FREE;
			    } break;
case 51:
# line 289 "cgram.tmp.y"
{ defid( tymerge(yypvt[-1].nodep,yypvt[-0].nodep), curclass);  stwart = instruct; } break;
case 52:
# line 290 "cgram.tmp.y"
{yyval.nodep=yypvt[-2].nodep;} break;
case 53:
# line 291 "cgram.tmp.y"
{ defid( tymerge(yypvt[-4].nodep,yypvt[-0].nodep), curclass);  stwart = instruct; } break;
case 56:
# line 297 "cgram.tmp.y"
{  if( !(instruct&INSTRUCT) ) uerror( "field outside of structure" );
			    if( yypvt[-0].intval<0 || yypvt[-0].intval >= FIELD ){
				uerror( "illegal field size" );
				yypvt[-0].intval = 1;
				}
			    defid( tymerge(yypvt[-3].nodep,yypvt[-2].nodep), FIELD|yypvt[-0].intval );
			    yyval.nodep = NIL;
			    } break;
case 57:
# line 307 "cgram.tmp.y"
{  if( !(instruct&INSTRUCT) ) uerror( "field outside of structure" );
			    (void) falloc( stab, yypvt[-0].intval, -1, yypvt[-2].nodep );  /* alignment or hole */
			    yyval.nodep = NIL;
			    } break;
case 58:
# line 312 "cgram.tmp.y"
{  yyval.nodep = NIL; } break;
case 59:
# line 317 "cgram.tmp.y"
{  umul:
				yyval.nodep = bdty( UNARY MUL, yypvt[-0].nodep, 0 ); } break;
case 60:
# line 320 "cgram.tmp.y"
{  uftn:
				yyval.nodep = bdty( UNARY CALL, yypvt[-2].nodep, 0 );  } break;
case 61:
# line 323 "cgram.tmp.y"
{  uary:
				yyval.nodep = bdty( LB, yypvt[-2].nodep, 0 );  } break;
case 62:
# line 326 "cgram.tmp.y"
{  bary:
				if( (int)yypvt[-1].intval <= 0 ) werror( "zero or negative subscript" );
				yyval.nodep = bdty( LB, yypvt[-3].nodep, yypvt[-1].intval );  } break;
case 63:
# line 330 "cgram.tmp.y"
{  yyval.nodep = bdty( NAME, NIL, yypvt[-0].intval );  } break;
case 64:
# line 332 "cgram.tmp.y"
{ yyval.nodep=yypvt[-1].nodep; } break;
case 65:
# line 335 "cgram.tmp.y"
{  goto umul; } break;
case 66:
# line 337 "cgram.tmp.y"
{  goto uftn; } break;
case 67:
# line 339 "cgram.tmp.y"
{  goto uary; } break;
case 68:
# line 341 "cgram.tmp.y"
{  goto bary; } break;
case 69:
# line 343 "cgram.tmp.y"
{ yyval.nodep = yypvt[-1].nodep; } break;
case 70:
# line 345 "cgram.tmp.y"
{
				if( blevel!=0 ) uerror("function declaration in bad context");
				yyval.nodep = bdty( UNARY CALL, bdty(NAME,NIL,yypvt[-2].intval), 0 );
				stwart = 0;
				} break;
case 71:
# line 351 "cgram.tmp.y"
{
				yyval.nodep = bdty( UNARY CALL, bdty(NAME,NIL,yypvt[-1].intval), 0 );
				stwart = 0;
				} break;
case 72:
# line 358 "cgram.tmp.y"
{
				/* turn off typedefs for argument names */
				stwart = SEENAME;
				if( stab[yypvt[-1].intval].sclass == SNULL )
				    stab[yypvt[-1].intval].stype = FTN;
				} break;
case 73:
# line 367 "cgram.tmp.y"
{ ftnarg( yypvt[-0].intval );  stwart = SEENAME; } break;
case 74:
# line 369 "cgram.tmp.y"
{ ftnarg( yypvt[-0].intval );  stwart = SEENAME; } break;
case 77:
# line 375 "cgram.tmp.y"
{yyval.nodep=yypvt[-2].nodep;} break;
case 79:
# line 379 "cgram.tmp.y"
{  int id;

			    defid( yypvt[-0].nodep = tymerge(yypvt[-1].nodep,yypvt[-0].nodep), curclass);
			    id = yypvt[-0].nodep->tn.rval;
			    beginit(id);
			    if( stab[id].sclass == AUTO ||
				stab[id].sclass == REGISTER ||
				stab[id].sclass == STATIC )
				stab[id].suse = -lineno;
			    } break;
case 81:
# line 393 "cgram.tmp.y"
{  nidcl( tymerge(yypvt[-1].nodep,yypvt[-0].nodep) ); } break;
case 82:
# line 395 "cgram.tmp.y"
{  defid( tymerge(yypvt[-1].nodep,yypvt[-0].nodep), uclass(curclass) );
			    if( paramno > 0 ){
				uerror( "illegal argument" );
				paramno = 0;
				}
			} break;
case 83:
# line 403 "cgram.tmp.y"
{  doinit( yypvt[-0].nodep );
			    endinit(); } break;
case 84:
# line 406 "cgram.tmp.y"
{  endinit(); } break;
case 85:
# line 408 "cgram.tmp.y"
{  fixinit(); } break;
case 88:
# line 417 "cgram.tmp.y"
{  doinit( yypvt[-0].nodep ); } break;
case 89:
# line 419 "cgram.tmp.y"
{  irbrace(); } break;
case 95:
# line 437 "cgram.tmp.y"
{  ilbrace(); } break;
case 98:
# line 447 "cgram.tmp.y"
{  
#ifndef LINT
			    if( nerrors == 0 ) prcstab(blevel);
#endif
			    --blevel;
			    if( blevel == 1 ) blevel = 0;
			    clearst( blevel );
			    checkst( blevel );
			    autooff = *--psavbc;
			    regvar = *--psavbc;
			    } break;
case 99:
# line 461 "cgram.tmp.y"
{  --blevel;
			    if( blevel == 1 ) blevel = 0;
			    clearst( blevel );
			    checkst( blevel );
			    autooff = *--psavbc;
			    regvar = *--psavbc;
			    } break;
case 100:
# line 471 "cgram.tmp.y"
{  if( blevel == 1 ) dclargs();
			    ++blevel;
			    if( psavbc > &asavbc[BCSZ-2] ) cerror( "nesting too deep" );
			    *psavbc++ = regvar;
			    *psavbc++ = autooff;
			    } break;
case 101:
# line 480 "cgram.tmp.y"
{ ecomp( yypvt[-1].nodep ); } break;
case 103:
# line 483 "cgram.tmp.y"
{ deflab(yypvt[-1].intval);
			   reached = 1;
			   } break;
case 104:
# line 487 "cgram.tmp.y"
{  if( yypvt[-1].intval != NOLAB ){
				deflab( yypvt[-1].intval );
				reached = 1;
				}
			    } break;
case 105:
# line 493 "cgram.tmp.y"
{  branch(  contlab );
			    deflab( brklab );
			    if( (flostat&FBRK) || !(flostat&FLOOP)) reached = 1;
			    else reached = 0;
			    resetbc(0);
			    } break;
case 106:
# line 500 "cgram.tmp.y"
{  deflab( contlab );
			    if( flostat & FCONT ) reached = 1;
			    ecomp( buildtree( CBRANCH, buildtree( NOT, yypvt[-2].nodep, NIL ), bcon( yypvt[-6].intval ) ) );
			    deflab( brklab );
			    reached = 1;
			    resetbc(0);
			    } break;
case 107:
# line 508 "cgram.tmp.y"
{  deflab( contlab );
			    if( flostat&FCONT ) reached = 1;
			    if( yypvt[-2].nodep ) ecomp( yypvt[-2].nodep );
			    branch( yypvt[-3].intval );
			    deflab( brklab );
			    if( (flostat&FBRK) || !(flostat&FLOOP) ) reached = 1;
			    else reached = 0;
			    resetbc(0);
			    } break;
case 108:
# line 518 "cgram.tmp.y"
{  if( reached ) branch( brklab );
			    deflab( yypvt[-1].intval );
			   swend();
			    deflab(brklab);
			    if( (flostat&FBRK) || !(flostat&FDEF) ) reached = 1;
			    resetbc(FCONT);
			    } break;
case 109:
# line 526 "cgram.tmp.y"
{  if( brklab == NOLAB ) uerror( "illegal break");
			    else if(reached) branch( brklab );
			    flostat |= FBRK;
			    if( brkflag ) goto rch;
			    reached = 0;
			    } break;
case 110:
# line 533 "cgram.tmp.y"
{  if( contlab == NOLAB ) uerror( "illegal continue");
			    else branch( contlab );
			    flostat |= FCONT;
			    goto rch;
			    } break;
case 111:
# line 539 "cgram.tmp.y"
{  retstat |= NRETVAL;
			    branch( retlab );
			rch:
			    if( !reached ) werror( "statement not reached");
			    reached = 0;
			    } break;
case 112:
# line 546 "cgram.tmp.y"
{  register NODE *temp;
			    idname = curftn;
			    temp = buildtree( NAME, NIL, NIL );
			    if(temp->in.type == TVOID)
				uerror("void function %s cannot return value",
					stab[idname].sname);
			    temp->in.type = DECREF( temp->in.type );
			    temp = buildtree( RETURN, temp, yypvt[-1].nodep );
			    /* now, we have the type of the RHS correct */
			    temp->in.left->in.op = FREE;
			    temp->in.op = FREE;
			    ecomp( buildtree( FORCE, temp->in.right, NIL ) );
			    retstat |= RETVAL;
			    branch( retlab );
			    reached = 0;
			    } break;
case 113:
# line 563 "cgram.tmp.y"
{  register NODE *q;
			    q = block( FREE, NIL, NIL, INT|ARY, 0, INT );
			    q->tn.rval = idname = yypvt[-1].intval;
			    defid( q, ULABEL );
			    stab[idname].suse = -lineno;
			    branch( stab[idname].offset );
			    goto rch;
			    } break;
case 118:
# line 577 "cgram.tmp.y"
{  register NODE *q;
			    q = block( FREE, NIL, NIL, INT|ARY, 0, LABEL );
			    q->tn.rval = yypvt[-1].intval;
			    defid( q, LABEL );
			    reached = 1;
			    } break;
case 119:
# line 584 "cgram.tmp.y"
{  addcase(yypvt[-1].nodep);
			    reached = 1;
			    } break;
case 120:
# line 588 "cgram.tmp.y"
{  reached = 1;
			    adddef();
			    flostat |= FDEF;
			    } break;
case 121:
# line 594 "cgram.tmp.y"
{  savebc();
			    if( !reached ) werror( "loop not entered at top");
			    brklab = getlab();
			    contlab = getlab();
			    deflab( yyval.intval = getlab() );
			    reached = 1;
			    } break;
case 122:
# line 603 "cgram.tmp.y"
{  ecomp( buildtree( CBRANCH, yypvt[-1].nodep, bcon( yyval.intval=getlab()) ) ) ;
			    reached = 1;
			    } break;
case 123:
# line 608 "cgram.tmp.y"
{  if( reached ) branch( yyval.intval = getlab() );
			    else yyval.intval = NOLAB;
			    deflab( yypvt[-2].intval );
			    reached = 1;
			    } break;
case 124:
# line 616 "cgram.tmp.y"
{  savebc();
			    if( !reached ) werror( "loop not entered at top");
			    if( yypvt[-1].nodep->in.op == ICON && yypvt[-1].nodep->tn.lval != 0 ) flostat = FLOOP;
			    deflab( contlab = getlab() );
			    reached = 1;
			    brklab = getlab();
			    if( flostat == FLOOP ) tfree( yypvt[-1].nodep );
			    else ecomp( buildtree( CBRANCH, yypvt[-1].nodep, bcon( brklab) ) );
			    } break;
case 125:
# line 627 "cgram.tmp.y"
{  if( yypvt[-3].nodep ) ecomp( yypvt[-3].nodep );
			    else if( !reached ) werror( "loop not entered at top");
			    savebc();
			    contlab = getlab();
			    brklab = getlab();
			    deflab( yyval.intval = getlab() );
			    reached = 1;
			    if( yypvt[-1].nodep ) ecomp( buildtree( CBRANCH, yypvt[-1].nodep, bcon( brklab) ) );
			    else flostat |= FLOOP;
			    } break;
case 126:
# line 639 "cgram.tmp.y"
{  register NODE *q;
			
			    savebc();
			    brklab = getlab();
			    q = yypvt[-1].nodep;
			    switch( q->in.type ) {
			    case CHAR:	case UCHAR:
			    case SHORT:	case USHORT:
			    case INT:	case UNSIGNED:
			    case MOE:	case ENUMTY:
				    break;
			    default:
				werror("switch expression not type int");
				q = makety( q, INT, q->fn.cdim, q->fn.csiz );
				}
#ifdef LINT
			    if( hflag && q->in.op == ICON )
				werror( "constant switch expression" );
#endif
			    ecomp( buildtree( FORCE, q, NIL ) );
			    branch( yyval.intval = getlab() );
			    swstart();
			    reached = 0;
			    } break;
case 127:
# line 665 "cgram.tmp.y"
{ yyval.intval=instruct; stwart=instruct=0; } break;
case 128:
# line 667 "cgram.tmp.y"
{  yyval.intval = icons( yypvt[-0].nodep );  instruct=yypvt[-1].intval; } break;
case 130:
# line 671 "cgram.tmp.y"
{ yyval.nodep=0; } break;
case 132:
# line 676 "cgram.tmp.y"
{  goto bop; } break;
case 133:
# line 680 "cgram.tmp.y"
{
			preconf:
			    if( yychar==RELOP||yychar==EQUOP||yychar==AND||yychar==OR||yychar==ER ){
			    precplaint:
				if( hflag ) werror( "precedence confusion possible: parenthesize!" );
				}
			bop:
			    yyval.nodep = buildtree( yypvt[-1].intval, yypvt[-2].nodep, yypvt[-0].nodep );
			    } break;
case 134:
# line 690 "cgram.tmp.y"
{  yypvt[-1].intval = COMOP;
			    goto bop;
			    } break;
case 135:
# line 694 "cgram.tmp.y"
{  goto bop; } break;
case 136:
# line 696 "cgram.tmp.y"
{  if(yychar==SHIFTOP) goto precplaint; else goto bop; } break;
case 137:
# line 698 "cgram.tmp.y"
{  if(yychar==SHIFTOP ) goto precplaint; else goto bop; } break;
case 138:
# line 700 "cgram.tmp.y"
{  if(yychar==PLUS||yychar==MINUS) goto precplaint; else goto bop; } break;
case 139:
# line 702 "cgram.tmp.y"
{  goto bop; } break;
case 140:
# line 704 "cgram.tmp.y"
{  goto preconf; } break;
case 141:
# line 706 "cgram.tmp.y"
{  if( yychar==RELOP||yychar==EQUOP ) goto preconf;  else goto bop; } break;
case 142:
# line 708 "cgram.tmp.y"
{  if(yychar==RELOP||yychar==EQUOP) goto preconf; else goto bop; } break;
case 143:
# line 710 "cgram.tmp.y"
{  if(yychar==RELOP||yychar==EQUOP) goto preconf; else goto bop; } break;
case 144:
# line 712 "cgram.tmp.y"
{  goto bop; } break;
case 145:
# line 714 "cgram.tmp.y"
{  goto bop; } break;
case 146:
# line 716 "cgram.tmp.y"
{  abop:
				yyval.nodep = buildtree( ASG yypvt[-2].intval, yypvt[-3].nodep, yypvt[-0].nodep );
				} break;
case 147:
# line 720 "cgram.tmp.y"
{  goto abop; } break;
case 148:
# line 722 "cgram.tmp.y"
{  goto abop; } break;
case 149:
# line 724 "cgram.tmp.y"
{  goto abop; } break;
case 150:
# line 726 "cgram.tmp.y"
{  goto abop; } break;
case 151:
# line 728 "cgram.tmp.y"
{  goto abop; } break;
case 152:
# line 730 "cgram.tmp.y"
{  goto abop; } break;
case 153:
# line 732 "cgram.tmp.y"
{  goto abop; } break;
case 154:
# line 734 "cgram.tmp.y"
{  yyval.nodep=buildtree(QUEST, yypvt[-4].nodep, buildtree( COLON, yypvt[-2].nodep, yypvt[-0].nodep ) );
			    } break;
case 155:
# line 737 "cgram.tmp.y"
{  werror( "old-fashioned assignment operator" );  goto bop; } break;
case 156:
# line 739 "cgram.tmp.y"
{  goto bop; } break;
case 158:
# line 743 "cgram.tmp.y"
{  yyval.nodep = buildtree( yypvt[-0].intval, yypvt[-1].nodep, bcon(1) ); } break;
case 159:
# line 745 "cgram.tmp.y"
{ ubop:
			    yyval.nodep = buildtree( UNARY yypvt[-1].intval, yypvt[-0].nodep, NIL );
			    } break;
case 160:
# line 749 "cgram.tmp.y"
{  if( ISFTN(yypvt[-0].nodep->in.type) || ISARY(yypvt[-0].nodep->in.type) ){
				werror( "& before array or function: ignored" );
				yyval.nodep = yypvt[-0].nodep;
				}
			    else if( yypvt[-0].nodep->in.op == UNARY MUL &&
				     (yypvt[-0].nodep->in.left->in.op == STASG ||
				      yypvt[-0].nodep->in.left->in.op == STCALL ||
				      yypvt[-0].nodep->in.left->in.op == UNARY STCALL) ){
				/* legal trees but not available to users */
				uerror( "unacceptable operand of &" );
				goto ubop;
				}
			    else goto ubop;
			    } break;
case 161:
# line 764 "cgram.tmp.y"
{  goto ubop; } break;
case 162:
# line 766 "cgram.tmp.y"
{
			    yyval.nodep = buildtree( yypvt[-1].intval, yypvt[-0].nodep, NIL );
			    } break;
case 163:
# line 770 "cgram.tmp.y"
{  yyval.nodep = buildtree( yypvt[-1].intval==INCR ? ASG PLUS : ASG MINUS,
						yypvt[-0].nodep,
						bcon(1)  );
			    } break;
case 164:
# line 775 "cgram.tmp.y"
{  yyval.nodep = doszof( yypvt[-0].nodep ); --nsizeof; } break;
case 165:
# line 777 "cgram.tmp.y"
{  yyval.nodep = buildtree( CAST, yypvt[-2].nodep, yypvt[-0].nodep );
			    yyval.nodep->in.left->in.op = FREE;
			    yyval.nodep->in.op = FREE;
			    yyval.nodep = yyval.nodep->in.right;
			    } break;
case 166:
# line 783 "cgram.tmp.y"
{  yyval.nodep = doszof( yypvt[-1].nodep ); --nsizeof; } break;
case 167:
# line 785 "cgram.tmp.y"
{  yyval.nodep = buildtree( UNARY MUL, buildtree( PLUS, yypvt[-3].nodep, yypvt[-1].nodep ), NIL ); } break;
case 168:
# line 787 "cgram.tmp.y"
{  yyval.nodep=buildtree(UNARY CALL,yypvt[-1].nodep,NIL); } break;
case 169:
# line 789 "cgram.tmp.y"
{  yyval.nodep=buildtree(CALL,yypvt[-2].nodep,yypvt[-1].nodep); } break;
case 170:
# line 791 "cgram.tmp.y"
{  if( yypvt[-1].intval == DOT ){
				if( notlval( yypvt[-2].nodep ) &&
				    !(yypvt[-2].nodep->in.op == UNARY MUL &&
				      (yypvt[-2].nodep->in.left->in.op == STASG ||
				       yypvt[-2].nodep->in.left->in.op == STCALL ||
				       yypvt[-2].nodep->in.left->in.op == UNARY STCALL)) )
				    uerror("structure reference must be addressable");
				yypvt[-2].nodep = buildtree( UNARY AND, yypvt[-2].nodep, NIL );
				}
			    idname = yypvt[-0].intval;
			    yyval.nodep = buildtree( STREF, yypvt[-2].nodep, buildtree( NAME, NIL, NIL ) );
			    } break;
case 171:
# line 804 "cgram.tmp.y"
{  idname = yypvt[-0].intval;
			    /* recognize identifiers in initializations */
			    if( blevel==0 && stab[idname].stype == UNDEF ) {
				register NODE *q;
#ifndef FLEXNAMES
				werror( "undeclared initializer name %.8s", stab[idname].sname );
#else
				werror( "undeclared initializer name %s", stab[idname].sname );
#endif
				q = block( FREE, NIL, NIL, INT, 0, INT );
				q->tn.rval = idname;
				defid( q, EXTERN );
				}
			    yyval.nodep=buildtree(NAME,NIL,NIL);
			    if( nsizeof == 0 )
				stab[yypvt[-0].intval].suse = -lineno;
			} break;
case 172:
# line 822 "cgram.tmp.y"
{  yyval.nodep=bcon(0);
			    yyval.nodep->tn.lval = lastcon;
			    yyval.nodep->tn.rval = NONAME;
			    if( yypvt[-0].intval ) yyval.nodep->fn.csiz = yyval.nodep->in.type = ctype(LONG);
			    } break;
case 173:
# line 828 "cgram.tmp.y"
{  yyval.nodep=buildtree(FCON,NIL,NIL);
			    yyval.nodep->fpn.fval = fcon;
			    } break;
case 174:
# line 832 "cgram.tmp.y"
{  yyval.nodep=buildtree(DCON,NIL,NIL);
			    yyval.nodep->dpn.dval = dcon;
			    } break;
case 175:
# line 836 "cgram.tmp.y"
{  yyval.nodep = getstr(); /* get string contents */ } break;
case 176:
# line 838 "cgram.tmp.y"
{ yyval.nodep=yypvt[-1].nodep; } break;
case 177:
# line 842 "cgram.tmp.y"
{
			yyval.nodep = tymerge( yypvt[-1].nodep, yypvt[-0].nodep );
			yyval.nodep->in.op = NAME;
			yypvt[-1].nodep->in.op = FREE;
			} break;
case 178:
# line 850 "cgram.tmp.y"
{ ++nsizeof; } break;
case 179:
# line 854 "cgram.tmp.y"
{ yyval.nodep = bdty( NAME, NIL, -1 ); } break;
case 180:
# line 856 "cgram.tmp.y"
{ yyval.nodep = bdty( UNARY CALL, bdty(NAME,NIL,-1),0); } break;
case 181:
# line 858 "cgram.tmp.y"
{  yyval.nodep = bdty( UNARY CALL, yypvt[-3].nodep, 0 ); } break;
case 182:
# line 860 "cgram.tmp.y"
{  goto umul; } break;
case 183:
# line 862 "cgram.tmp.y"
{  goto uary; } break;
case 184:
# line 864 "cgram.tmp.y"
{  goto bary;  } break;
case 185:
# line 866 "cgram.tmp.y"
{ yyval.nodep = yypvt[-1].nodep; } break;
case 186:
# line 870 "cgram.tmp.y"
{  if( stab[yypvt[-1].intval].stype == UNDEF ){
				register NODE *q;
				q = block( FREE, NIL, NIL, FTN|INT, 0, INT );
				q->tn.rval = yypvt[-1].intval;
				defid( q, EXTERN );
				}
			    idname = yypvt[-1].intval;
			    yyval.nodep=buildtree(NAME,NIL,NIL);
			    stab[idname].suse = -lineno;
			} break;
		}
		goto yystack;  /* stack new state and value */

	}
