#!/usr/bin/env python3
"""Count bytes in use per vitaGL memory pool instead of walking the heap.

vglMemFree() asked sceClibMspaceMallocStats() for every query. That call
walks the whole pool, and the RAM pool fragments as a game runs: on the Vita
one query went from about 1 ms to over 100 ms in F&H2 after 20 minutes of
battle animations. The runtime asks several times per texture upload and on
every 30th frame, so battles got slower the longer the game ran.

Each pool allocation and free now adds or subtracts the block's usable size
(one header read), and vglMemFree() returns capacity minus that count.
"""
from pathlib import Path
import sys

MARK = 'vgl_pool_used'

DECL = """static size_t mempool_size[VGL_MEM_ALL] = {0, 0, 0, 0, 0}; // sizes of heap memlbocks (VRAM, RAM, PHYCONT RAM, EXTERNAL)
"""
DECL_NEW = DECL + """#ifndef HAVE_CUSTOM_HEAP
// Bytes in use per pool, kept on each allocation and free (see vglMemFree).
static size_t vgl_pool_cap[VGL_MEM_ALL] = {0, 0, 0, 0, 0};
static size_t vgl_pool_used[VGL_MEM_ALL] = {0, 0, 0, 0, 0};
static inline void *vgl_pool_add(vglMemType type, void *ptr) {
	if (ptr)
		__atomic_add_fetch(&vgl_pool_used[type], sceClibMspaceMallocUsableSize(ptr), __ATOMIC_RELAXED);
	return ptr;
}
static inline void vgl_pool_sub(vglMemType type, void *ptr) {
	if (ptr)
		__atomic_sub_fetch(&vgl_pool_used[type], sceClibMspaceMallocUsableSize(ptr), __ATOMIC_RELAXED);
}
#endif
"""

REPLACEMENTS = [
    (DECL, DECL_NEW),
    ("""				mempool_mspace[i] = sceClibMspaceCreate(mempool_addr[i], mempool_size[i]);
""",
     """				mempool_mspace[i] = sceClibMspaceCreate(mempool_addr[i], mempool_size[i]);
				if (mempool_mspace[i]) {
					SceClibMspaceStats st;
					sceClibMspaceMallocStats(mempool_mspace[i], &st);
					vgl_pool_cap[i] = st.capacity;
					vgl_pool_used[i] = st.current_in_use;
				}
"""),
    ("""		SceClibMspaceStats stats;
		sceClibMspaceMallocStats(mempool_mspace[type], &stats);
		return stats.capacity - stats.current_in_use;
""",
     """		const size_t used = __atomic_load_n(&vgl_pool_used[type], __ATOMIC_RELAXED);
		return vgl_pool_cap[type] > used ? vgl_pool_cap[type] - used : 0;
"""),
    ("""	else if (mempool_mspace[type])
		sceClibMspaceFree(mempool_mspace[type], ptr);
""",
     """	else if (mempool_mspace[type]) {
		vgl_pool_sub(type, ptr);
		sceClibMspaceFree(mempool_mspace[type], ptr);
	}
"""),
    ("""		return sceClibMspaceMalloc(mempool_mspace[type], size);
""",
     """		return vgl_pool_add(type, sceClibMspaceMalloc(mempool_mspace[type], size));
"""),
    ("""		return sceClibMspaceCalloc(mempool_mspace[type], num, size);
""",
     """		return vgl_pool_add(type, sceClibMspaceCalloc(mempool_mspace[type], num, size));
"""),
    ("""		return sceClibMspaceMemalign(mempool_mspace[type], alignment, size);
""",
     """		return vgl_pool_add(type, sceClibMspaceMemalign(mempool_mspace[type], alignment, size));
"""),
    ("""	else if (mempool_mspace[type])
		return sceClibMspaceRealloc(mempool_mspace[type], ptr, size);
""",
     """	else if (mempool_mspace[type]) {
		const size_t old_size = ptr ? sceClibMspaceMallocUsableSize(ptr) : 0;
		void *res = sceClibMspaceRealloc(mempool_mspace[type], ptr, size);
		if (res) {
			__atomic_sub_fetch(&vgl_pool_used[type], old_size, __ATOMIC_RELAXED);
			vgl_pool_add(type, res);
		}
		return res;
	}
"""),
]


def main() -> None:
    path = Path(sys.argv[1]) / 'utils/mem_utils.c'
    source = path.read_text()
    if MARK in source:
        print(f'{path.name}: pool counter already applied')
        return
    for old, new in REPLACEMENTS:
        if source.count(old) != 1:
            raise SystemExit(f'{path}: expected one anchor: {old.strip()[:70]}')
        source = source.replace(old, new, 1)
    path.write_text(source)


if __name__ == '__main__':
    main()
