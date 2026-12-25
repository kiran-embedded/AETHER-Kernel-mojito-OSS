/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 kiran-embedded <https://github.com/kiran-embedded>
 * Project AETHER — Xiaomi Redmi Note 10 (mojito / sunny)
 */
#include <linux/linkage.h>

	.section .rodata
	.balign 8
GLOBAL(aether_powerhint_blob_start)
	.incbin "kernel/aether/powerhint_scrambled.bin"
GLOBAL(aether_powerhint_blob_end)
