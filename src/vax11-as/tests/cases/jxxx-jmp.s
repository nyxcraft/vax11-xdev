/* The same spans with -J, which expands an over-long jxxx to a jmp instead
 * of a brw (jxxxJUMP). */
/* The same spans with -J, which expands an over-long jxxx to a jmp instead
 * of a brw (jxxxJUMP). */
	.text
	jeql	near
	jneq	far
	jbr	far
	jlss	back
back:
	nop
near:
	.space	100
	jeql	near
	.space	200
far:
	nop
	jbr	back
