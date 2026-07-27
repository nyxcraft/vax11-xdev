/* .lsym requires an absolute value; a text-relative one is rejected. */
	.text
lbl:
	.lsym	good,42
	.lsym	bad,lbl
	.byte	1
