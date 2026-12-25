// SMRPG: the field walk of IL2CPP's liveness search, with the fields of each class worked out once (issue #29).
//
// Leaving a battle or a map the game asks Resources.UnloadUnusedAssets(): the engine walks every live object to find
// the assets still used, with the game thread stopped. The game's own function (f_7000069634, "walk" here) asks, for
// every object, for the fields of its class, and for every field up to four functions what it is (static, a struct
// with references inside, a reference...). The answers depend only on the class. Here they are asked the first time a
// class is met, with the game's own functions and in its order, and kept; after that an object costs a load per field.
// The objects found, their order and what gets marked are the same: every reference still goes to the game's own
// "an object was found" (f_700006981c), and whatever this code does not expect in a class goes to the game's walk.
//
// The generated f_7000069634 calls smrpg_walk_fields first (tools/patches.py SMRPG_NATIVE). LARECOMP_GC_PLAIN=1
// leaves everything to the game's code.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "scene_walk.h"

// by their address in main 1.0.0 (smrpg_addr: the same one in the version being played)
#define WALK smrpg_addr(0x7000069634ull)       // (object, is it a struct, its class, state) -> something was added
#define NEXT_FIELD smrpg_addr(0x700005a4ecull) // (class, iterator*) -> FieldInfo*, 0 after the last one
#define TYPE_CLASS smrpg_addr(0x7000064c70ull) // (type definition index) -> class
#define CAN_HOLD smrpg_addr(0x700006997cull)   // (type) -> a struct whose own fields have to be walked
#define FOUND smrpg_addr(0x700006981cull)      // (object, state) -> added to the objects still to walk
#define METADATA smrpg_addr(0x7003a9d780ull)   // { the game's metadata, its header }

// Il2CppClass, FieldInfo, Il2CppType and the metadata header: the offsets the walk itself reads
#define CLASS_NAME 0x10
#define CLASS_BYVAL_BITS 0x28   // bit 31: a value type
#define CLASS_PARENT 0x58
#define CLASS_FIELDS 0x80
#define CLASS_FIELD_COUNT 0x120
#define CLASS_FLAGS 0x132       // bit 1: objects of it may hold references
#define FIELD_TYPE 0x08
#define FIELD_OFFSET 0x18
#define TYPE_BITS 0x08          // attributes (low 16 bits), type code (bits 16-23), byref (bit 29)
#define HEADER_TYPEDEFS 0xa0    // offset of the type definitions in the metadata
#define TYPEDEF_SIZE 0x58
#define OBJECT_HEADER 0x10      // (a struct's field offsets count from the header it does not have)

#define ATTR_STATIC 0x10u
#define ATTR_LITERAL 0x40u
#define TYPE_STRING 0x0e
#define TYPE_CLASS_REF 0x12
#define TYPE_ARRAY 0x14
#define TYPE_GENERICINST 0x15
#define TYPE_OBJECT 0x1c
#define TYPE_SZARRAY 0x1d
#define BYREF 0x20000000u

enum { REF, STRUCT, STRUCT_GENERIC };

typedef struct {
    uint64_t data;  // STRUCT: the struct's class; STRUCT_GENERIC: the Il2CppGenericClass (its class at +0x18)
    int32_t off;
    uint8_t kind;
} WalkField;

typedef struct {
    uint64_t klass, name, fields;  // what the plan was made from: checked on every use
    uint16_t count, n;
    bool unusual;                  // something in it this code does not handle: the game's walk does that class
    WalkField f[];
} Plan;

// Per thread: the search runs on three of the game's threads, each with its own cache, so no locks. Forgotten at the
// start of each unload.
static __thread struct {
    Plan **table;
    size_t cap, used;
    unsigned seen;
    int depth;
} cache;

static volatile unsigned generation;
static GuestFn walk_fn, next_field_fn, type_class_fn, can_hold_fn, found_fn;
static bool ready;
extern int g_gc_plain;

void smrpg_walk_init(void) {
    walk_fn = dispatch_lookup(WALK);
    next_field_fn = dispatch_lookup(NEXT_FIELD);
    type_class_fn = dispatch_lookup(TYPE_CLASS);
    can_hold_fn = dispatch_lookup(CAN_HOLD);
    found_fn = dispatch_lookup(FOUND);
    ready = METADATA && walk_fn && next_field_fn && type_class_fn && can_hold_fn && found_fn;
}

void smrpg_walk_forget(void) { __atomic_add_fetch(&generation, 1, __ATOMIC_RELAXED); }

RT_ON_RESET(walk_reset) { smrpg_walk_forget(); }  // (a restart in place rebuilds the game's memory)

static uint64_t call(Cpu *c, GuestFn fn, uint64_t a, uint64_t b, uint64_t lr) {
    c->x[0] = a;
    c->x[1] = b;
    c->x[30] = lr;
    fn(c);
    return c->x[0];
}

// the class of the type definition a metadata handle points at (the game's own arithmetic)
static uint64_t class_of_handle(Cpu *c, uint64_t handle) {
    uint64_t meta = LD64(METADATA), header = LD64(METADATA + 8);
    uint64_t first = meta + (uint64_t)(int64_t)(int32_t)LD32(header + HEADER_TYPEDEFS);
    uint32_t index = (uint32_t)((handle - first) >> 3) * 0xba2e8ba3u;  // (/ TYPEDEF_SIZE, an exact multiple)
    return call(c, type_class_fn, index, 0, WALK);
}

static void forget_all(void) {
    for (size_t i = 0; i < cache.cap; i++) free(cache.table[i]);
    free(cache.table);
    cache.table = NULL;
    cache.cap = cache.used = 0;
}

static size_t slot_of(Plan **table, size_t cap, uint64_t klass) {
    size_t i = (size_t)((klass >> 4) * 0x9e3779b97f4a7c15ull >> 32) & (cap - 1);
    while (table[i] && table[i]->klass != klass) i = (i + 1) & (cap - 1);
    return i;
}

// The fields of one class (not its parents'), asked exactly as the game's walk asks them. NULL: no memory.
static Plan *make_plan(Cpu *c, uint64_t klass) {
    size_t n = 0, cap = 8;
    Plan *p = malloc(sizeof *p + cap * sizeof *p->f);
    if (!p) return NULL;
    p->unusual = false;
    uint64_t sp = c->sp;
    c->sp = sp - 0x20;  // (the iterator, on the guest's stack)
    uint64_t iter = c->sp;
    ST64(iter, 0);
    uint64_t field;
    while ((field = call(c, next_field_fn, klass, iter, WALK)) != 0) {
        uint64_t type = LD64(field + FIELD_TYPE);
        if (LD8(type + TYPE_BITS) & ATTR_STATIC) continue;
        if (!(call(c, can_hold_fn, type, 0, WALK) & 1)) {
            type = LD64(field + FIELD_TYPE);
            if (!type) continue;
            uint32_t bits = LD32(type + TYPE_BITS), code = (bits >> 16) & 0xff;
            if (bits & ATTR_LITERAL) continue;
            if (code == TYPE_STRING) continue;
            if (code != TYPE_CLASS_REF && code != TYPE_ARRAY && code != TYPE_OBJECT && code != TYPE_SZARRAY) {
                if (code != TYPE_GENERICINST) continue;
                uint64_t definition = class_of_handle(c, LD64(LD64(LD64(type))));
                if (LD32(definition + CLASS_BYVAL_BITS) >> 31) continue;  // (a struct with no references)
            }
        }
        bool holds = call(c, can_hold_fn, LD64(field + FIELD_TYPE), 0, WALK) & 1;
        int32_t off = (int32_t)LD32(field + FIELD_OFFSET);
        WalkField w = {0, off, REF};
        type = LD64(field + FIELD_TYPE);
        if (holds) {
            if (LD8(type + TYPE_BITS + 2) == TYPE_GENERICINST) {
                w.kind = STRUCT_GENERIC;
                w.data = LD64(type);
            } else {
                w.kind = STRUCT;
                w.data = type ? class_of_handle(c, LD64(type)) : 0;
                if (!w.data) p->unusual = true;
            }
        } else {
            if (off == -1) continue;  // (a thread-static field)
            uint32_t bits = LD32(type + TYPE_BITS), code = (bits >> 16) & 0xff;
            // (only where the game's "read a field" copies one pointer)
            if ((bits & BYREF) || (code != TYPE_CLASS_REF && code != TYPE_ARRAY && code != TYPE_OBJECT &&
                                   code != TYPE_SZARRAY && code != TYPE_GENERICINST))
                p->unusual = true;
        }
        if (n == cap) {
            Plan *q = realloc(p, sizeof *p + (cap *= 2) * sizeof *p->f);
            if (!q || n >= 0xffff) {
                free(q ? q : p);
                c->sp = sp;
                return NULL;
            }
            p = q;
        }
        p->f[n++] = w;
    }
    c->sp = sp;
    p->klass = klass;
    p->name = LD64(klass + CLASS_NAME);
    p->fields = LD64(klass + CLASS_FIELDS);
    p->count = LD16(klass + CLASS_FIELD_COUNT);
    p->n = (uint16_t)n;
    return p;
}

static Plan *plan_of(Cpu *c, uint64_t klass) {
    if (cache.cap) {
        Plan *p = cache.table[slot_of(cache.table, cache.cap, klass)];
        if (p && p->name == LD64(klass + CLASS_NAME) && p->fields == LD64(klass + CLASS_FIELDS) &&
            p->count == LD16(klass + CLASS_FIELD_COUNT))
            return p;
        if (p) return NULL;  // (not the class it was: leave it to the game; the next unload starts over)
    }
    Plan *p = make_plan(c, klass);
    if (!p) return NULL;
    if ((cache.used + 1) * 3 > cache.cap * 2) {
        size_t cap = cache.cap ? cache.cap * 2 : 1024;
        Plan **table = calloc(cap, sizeof *table);
        if (!table) {
            free(p);
            return NULL;
        }
        for (size_t i = 0; i < cache.cap; i++)
            if (cache.table[i]) table[slot_of(table, cap, cache.table[i]->klass)] = cache.table[i];
        free(cache.table);
        cache.table = table;
        cache.cap = cap;
    }
    cache.table[slot_of(cache.table, cache.cap, klass)] = p;
    cache.used++;
    return p;
}

// The plans of a class and its parents, the class itself first. 0: the game's walk has to do this one.
#define DEPTH 24
static int plans_of(Cpu *c, uint64_t klass, Plan **plans) {
    int n = 0;
    for (uint64_t k = klass; k; k = LD64(k + CLASS_PARENT)) {
        Plan *p = n < DEPTH ? plan_of(c, k) : NULL;
        if (!p || p->unusual) return 0;
        plans[n++] = p;
    }
    return n;
}

static bool walk(Cpu *c, uint64_t obj, bool is_struct, uint64_t klass, uint64_t state);

static bool walk_plans(Cpu *c, uint64_t base, Plan *const *plans, int n, uint64_t state) {
    bool added = false;
    for (int i = 0; i < n; i++) {
        const Plan *p = plans[i];
        for (unsigned k = 0; k < p->n; k++) {
            const WalkField *f = &p->f[k];
            uint64_t at = base + (uint64_t)(int64_t)f->off;
            if (f->kind == REF) {
                uint64_t v = LD64(at);
                // (the game's "found" does nothing for null and for an object already marked)
                if (v && !(LD64(v) & 1)) added |= call(c, found_fn, v, state, WALK) & 1;
            } else {
                uint64_t klass = f->kind == STRUCT ? f->data : LD64(f->data + 0x18);
                added |= walk(c, at, true, klass, state);
            }
        }
    }
    return added;
}

static bool walk(Cpu *c, uint64_t obj, bool is_struct, uint64_t klass, uint64_t state) {
    c->x[0] = obj;
    FN_ENTER(0x7000069634ull);  // (a safe point of the cooperative pause, as in the game's walk)
    if (!(LD8(klass + CLASS_FLAGS) & 2)) return false;
    Plan *plans[DEPTH];
    int n = plans_of(c, klass, plans);
    if (!n) {
        c->x[2] = klass;
        c->x[3] = state;
        return call(c, walk_fn, obj, is_struct, WALK) & 1;  // (it comes back to smrpg_walk_fields, which says no)
    }
    return walk_plans(c, is_struct ? obj - OBJECT_HEADER : obj, plans, n, state);
}

// The start of the generated f_7000069634. 1: done, the answer in x0. 0: the game's code goes on.
int smrpg_walk_fields(Cpu *c) {
    if (!ready || g_gc_plain) return 0;
    uint64_t obj = c->x[0], klass = c->x[2], state = c->x[3];
    bool is_struct = c->x[1] & 1;
    if (!cache.depth && cache.seen != generation) {
        forget_all();
        cache.seen = generation;
    }
    if (!(LD8(klass + CLASS_FLAGS) & 2)) return 0;  // (the game's code says no at once)
    cache.depth++;
    uint64_t lr = c->x[30];
    Plan *plans[DEPTH];
    int n = plans_of(c, klass, plans);
    if (!n) {  // (the game's walk, with the arguments it came with)
        c->x[0] = obj, c->x[1] = is_struct, c->x[2] = klass, c->x[3] = state, c->x[30] = lr;
        cache.depth--;
        return 0;
    }
    bool added = walk_plans(c, is_struct ? obj - OBJECT_HEADER : obj, plans, n, state);
    cache.depth--;
    c->x[30] = lr;
    c->x[0] = added;
    return 1;
}
