/* SPDX-License-Identifier: GPL-2.0 */
#include <linux/linkage.h>

	.section .rodata
	.balign 8
GLOBAL(aether_powerhint_blob_start)
	.incbin "kernel/aether/powerhint_scrambled.bin"
GLOBAL(aether_powerhint_blob_end)
