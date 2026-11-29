// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Reserves the whole guest address space at a fixed, identity-mapped location.
// This library is linked into the backend executable (libsuyu.so) and is also
// injected with LD_PRELOAD, so its constructor runs before main() and before
// any other allocation can claim the low address range. Switch titles require
// exclusive use of the 2^38 (NCE) / 2^39 address space, which cannot be
// guaranteed with a dynamically chosen mmap base.

#include <sys/mman.h>

#define HUGE_PAGE_SIZE 0x200000 // 2MiB Page Size
#define PAGE_SIZE 0x1000

#ifdef HAS_NCE
#define VIRTUAL_RESERVE_SIZE (1ULL << 38)
#else
#define VIRTUAL_RESERVE_SIZE (1ULL << 39)
#endif

__attribute__((visibility("default"))) void*  virtual_base = MAP_FAILED;
__attribute__((visibility("default"))) size_t virtual_last = VIRTUAL_RESERVE_SIZE;

static __attribute__((constructor, visibility("hidden"))) void preload() {
    for (uintptr_t i = PAGE_SIZE; i <= HUGE_PAGE_SIZE && MAP_FAILED == virtual_base; i <<= 1)
        virtual_base = mmap((void*)i, virtual_last - i, PROT_NONE,
                            MAP_NORESERVE | MAP_FIXED_NOREPLACE | MAP_PRIVATE | MAP_ANON, -1, 0);
}
