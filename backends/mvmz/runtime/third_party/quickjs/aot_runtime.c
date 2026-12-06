/* HardRPG AOT runtime: match function bytecode to compiled C, dump hot functions. */
#include <stdio.h>

static int aot_is_atom_byte(int fmt, int k)
{
    switch (fmt) {
    case OP_FMT_atom: case OP_FMT_atom_u8: case OP_FMT_atom_u16:
    case OP_FMT_atom_label_u8: case OP_FMT_atom_label_u16:
        return k >= 1 && k <= 4;
    default:
        return 0;
    }
}

/* FNV-1a over the bytecode with atom operands zeroed (atom numbers differ per run). */
static uint32_t aot_hash(const uint8_t *code, int len)
{
    uint32_t h = 2166136261u;
    int pos = 0, k;
    while (pos < len) {
        const JSOpCode *oi = &short_opcode_info(code[pos]);
        for (k = 0; k < oi->size && pos + k < len; k++) {
            uint8_t c = aot_is_atom_byte(oi->fmt, k) ? 0 : code[pos + k];
            h = (h ^ c) * 16777619u;
        }
        pos += oi->size;
    }
    return h;
}

#ifdef AOT_DUMP
static void aot_dump(JSRuntime *rt, JSFunctionBytecode *b)
{
    static FILE *f;
    static uint64_t min_ops = 0;
    static int init;
    char n1[ATOM_GET_STR_BUF_SIZE], n2[ATOM_GET_STR_BUF_SIZE];
    int i;
    if (!init) {
        const char *p = getenv("QJS_AOT_DUMP"), *m = getenv("QJS_AOT_MIN");
        init = 1;
        if (p) f = fopen(p, "w");
        if (m) min_ops = strtoull(m, NULL, 10);
    }
    if (!f || !b->byte_code_buf || b->aot_ops < min_ops || b->aot_ops == 0)
        return;
    fprintf(f, "{\"ops\":%llu,\"name\":\"%s\",\"file\":\"%s\",\"kind\":%d,\"hash\":%u,\"code\":\"",
            (unsigned long long)b->aot_ops, JS_AtomGetStrRT(rt, n1, sizeof(n1), b->func_name),
            b->has_debug ? JS_AtomGetStrRT(rt, n2, sizeof(n2), b->debug.filename) : "",
            b->func_kind, aot_hash(b->byte_code_buf, b->byte_code_len));
    for (i = 0; i < b->byte_code_len; i++)
        fprintf(f, "%02x", b->byte_code_buf[i]);
    fprintf(f, "\"}\n");
    fflush(f);
}
#endif

#ifdef AOT_ENABLED
typedef struct AotEntry {
    uint32_t hash;
    int len;
    const uint8_t *code; /* masked bytecode */
    AotFn *fn;
    const char *name;
} AotEntry;

#include "aot_gen.c"

static int aot_matched, aot_checked_count;

static void aot_lookup(JSFunctionBytecode *b)
{
    static int disabled = -1;
    uint32_t h;
    size_t i;
    b->aot_checked = 1;
    if (disabled < 0) {
#ifdef __vita__
        FILE *ff = fopen("ux0:/data/runtime_no_aot.flag", "rb");
        disabled = ff != NULL;
        if (ff) fclose(ff);
#else
        disabled = getenv("QJS_AOT_OFF") != NULL;
#endif
    }
    if (disabled || b->func_kind != JS_FUNC_NORMAL)
        return;
    aot_checked_count++;
    h = aot_hash(b->byte_code_buf, b->byte_code_len);
    for (i = 0; i < sizeof(aot_table) / sizeof(aot_table[0]); i++) {
        const AotEntry *e = &aot_table[i];
        int pos = 0, k, ok = 1;
        if (e->hash != h || e->len != b->byte_code_len)
            continue;
        while (pos < e->len && ok) {
            const JSOpCode *oi = &short_opcode_info(b->byte_code_buf[pos]);
            for (k = 0; k < oi->size; k++) {
                uint8_t c = aot_is_atom_byte(oi->fmt, k) ? 0 : b->byte_code_buf[pos + k];
                if (c != e->code[pos + k]) { ok = 0; break; }
            }
            pos += oi->size;
        }
        if (ok) {
            b->aot_fn = (void *)e->fn;
            aot_matched++;
#ifdef __vita__
            {
                FILE *lf = fopen("ux0:/data/runtime_aot.txt", aot_matched == 1 ? "w" : "a");
                if (lf) { fprintf(lf, "matched %d %s\n", aot_matched, e->name); fclose(lf); }
            }
#else
            if (getenv("QJS_AOT_VERBOSE"))
                fprintf(stderr, "[aot] matched %s\n", e->name);
#endif
            return;
        }
    }
}
#endif
