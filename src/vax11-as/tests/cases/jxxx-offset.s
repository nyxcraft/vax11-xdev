/* jxxx to `label +/- const' (e.g. `jbr start+2', as gas emits in crt0).  The
 * span resolver anchors on the label and folds the constant addend into the
 * displacement, so a label-relative jump resolves like a plain-label one --
 * forward or backward, positive or negative offset.  The last pair pins the
 * addend's effect on form selection: `near' sits at the byte-branch boundary,
 * so `jbr near' stays a byte branch while `jbr near+8' (just past 127) must
 * grow to a word branch. */
	.text
	jbr	fwd+2
	jbr	fwd-1
	movl	$1,r0
fwd:
	nop
	jbr	fwd+2
	jbr	fwd-1
	jeql	fwd+3

	jbr	near
	jbr	near+8
	.space	120
near:
	nop
