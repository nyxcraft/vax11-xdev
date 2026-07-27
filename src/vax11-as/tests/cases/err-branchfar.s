/* Past brw range (+-32767) and without -J there is no longer form to grow
 * into, so the span resolver has to give up and say so. */
	.text
	jeql	toofar
	.space	40000
toofar:
	nop
