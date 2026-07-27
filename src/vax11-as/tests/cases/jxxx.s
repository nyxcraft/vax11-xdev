/* The jxxx span resolver: a conditional jump whose target is in range stays a
 * byte branch; past 127 it grows a word branch.  .space sets the distances. */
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
