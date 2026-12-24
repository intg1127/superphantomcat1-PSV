/*
 * Copyright (C) 2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

/**
 * @file  patch.c
 * @brief Patching some of the .so internal functions or bridging them to native
 *        for better compatibility.
 */

#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdio.h>
#include <string.h>
#include <vitasdk.h>

#ifdef __cplusplus
extern "C"
{
#endif
	extern so_module so_mod;
#ifdef __cplusplus
};
#endif

#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX (0x0C20D050)

#include "utils/logger.h"
#include "utils/dialog.h"
#include "reimpl/sys.h"
#include <stdbool.h>

void __kuser_memory_barrier(void) {
	__sync_synchronize();
}

void kuser_patch(void) {
	/* Original layout: a fixed page at 0x9C000000 with the two trampolines at
	   the stock kuser offsets.  This is what the working builds used, so keep
	   it verbatim (minus the fatal dialog). */
	SceKernelAllocMemBlockKernelOpt opt;
	memset(&opt, 0, sizeof(opt));
	opt.size = sizeof(opt);
	opt.attr = 0x1;
	opt.field_C = (SceUInt32) 0x9C000000;

	if (kuKernelAllocMemBlock("atomic", SCE_KERNEL_MEMBLOCK_TYPE_USER_RX, 0x1000, &opt) < 0) {
		l_warn("kuser_patch skipped: atomic block unavailable");
		return;
	}

	uint32_t t_bar[2] = { 0xE51FF004u, (uint32_t) (uintptr_t) __kuser_memory_barrier };
	uint32_t t_cmp[2] = { 0xE51FF004u, (uint32_t) (uintptr_t) __atomic_cmpxchg };
	kuKernelCpuUnrestrictedMemcpy((void *) 0x9C000FA0, t_bar, sizeof(t_bar));
	kuKernelCpuUnrestrictedMemcpy((void *) 0x9C000FC0, t_cmp, sizeof(t_cmp));
	kuKernelFlushCaches((void *) 0x9C000000, 0x1000);

	uint32_t patched_addr;
	for (uint32_t addr = so_mod.text_base; addr < so_mod.text_base + so_mod.text_size; addr += 4) {
		uint32_t *a = (uint32_t *) addr;
		if (*a == 0xFFFF0FC0) {
			patched_addr = 0x9C000FC0;
			kuKernelCpuUnrestrictedMemcpy((void *) addr, &patched_addr, sizeof(uint32_t));
		} else if (*a == 0xFFFF0FA0) {
			patched_addr = 0x9C000FA0;
			kuKernelCpuUnrestrictedMemcpy((void *) addr, &patched_addr, sizeof(uint32_t));
		}
	}

	l_success("kuser trampolines installed");
}

void so_patch(void) {
	kuser_patch();
	// Sample hook with symbol name
	// hook_addr((uintptr_t)so_symbol(&so_mod, "_ZN6glitch2os7Printer5printEPKcz"), (uintptr_t)&hookedFunction);
	// Or with offset
	// hook_addr((uintptr_t)so_mod.text_base + 0xdeadbabe, (uintptr_t)&hookedFunction);
	// If you use SO_CONTINUE, define a so_hook before the function and assign to it
	// function_hook = hook_addr(...);
}