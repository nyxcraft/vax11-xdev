/* Calloc computed number*size in int and passed it to sbrk; a negative product
 * would have moved the break down, releasing memory still in use.  Reaching
 * the overflow needs more symbols than the machine can hold, so this case just
 * pins that ordinary symbol-table growth still works after the arithmetic was
 * widened and range checked. */
	.text
sym0:	.long	sym0
sym1:	.long	sym1
sym2:	.long	sym2
	.globl	sym0
	.globl	sym1
	.globl	sym2
