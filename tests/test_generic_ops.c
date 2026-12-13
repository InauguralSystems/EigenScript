/* Differential test of eigs_op_binary / eigs_op_unary over the operand
 * population owned by generic_ops_gen.py (#2512). */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eigs_embed.h"
#include "eigenscript.h"
#include "generic_ops_operands.h"
static int examined, failed;
static void fail(const char *s,const char *w){fprintf(stderr,"FAIL: %s: %s\n",s,w);failed++;}
static const char *detail(const char *s){const char*p=s?strstr(s,": "):NULL;return p?p+2:s;}
static void compare_binary(EigsOperator op,const char*a,const char*b,const char*tok){
 char src[512];snprintf(src,sizeof src,"%s %s %s",a,tok,b);
 EigsValue*w=eigs_eval_string(src);int we=eigs_has_error();char*wk=we&&eigs_last_error_kind()?xstrdup(eigs_last_error_kind()):NULL;char*wm=we&&eigs_last_error_message()?xstrdup(eigs_last_error_message()):NULL;eigs_clear_error();
 EigsValue*av=eigs_eval_string(a);if(eigs_has_error()){fail(a,"operand setup raised");eigs_clear_error();goto done;} EigsValue*bv=eigs_eval_string(b);if(eigs_has_error()){fail(b,"operand setup raised");eigs_value_release(av);eigs_clear_error();goto done;}
 EigsSlot as=slot_from_value(av),bs=slot_from_value(bv),gs=eigs_op_binary(op,as,bs);int ge=eigs_has_error();
 if(we!=ge)fail(src,"VM/export error status differs");else if(we){if(!wk||!eigs_last_error_kind()||strcmp(wk,eigs_last_error_kind()))fail(src,"error kind differs");if(!wm||!eigs_last_error_message()||strcmp(detail(wm),detail(eigs_last_error_message())))fail(src,"error message differs");}
 else {EigsValue*g=slot_to_value(gs);char*ws=value_to_string(w),*gt=value_to_string(g);if(w->type!=g->type)fail(src,"result kind differs");if(!values_equal(w,g)&&strcmp(ws,"nan"))fail(src,"result value differs");if(strcmp(ws,gt))fail(src,"printed form differs");free(ws);free(gt);eigs_value_release(g);}
 slot_decref(gs);slot_decref(as);slot_decref(bs);eigs_clear_error();
done: free(wk);free(wm);if(w)eigs_value_release(w);examined++;
}
static void compare_unary(EigsOperator op,const char*a,const char*tok){
 char src[256];snprintf(src,sizeof src,"%s%s",tok,a);EigsValue*w=eigs_eval_string(src);int we=eigs_has_error();char*wk=we&&eigs_last_error_kind()?xstrdup(eigs_last_error_kind()):NULL;char*wm=we&&eigs_last_error_message()?xstrdup(eigs_last_error_message()):NULL;eigs_clear_error();EigsValue*av=eigs_eval_string(a);if(eigs_has_error()){fail(a,"operand setup raised");eigs_clear_error();goto done;}EigsSlot as=slot_from_value(av),gs=eigs_op_unary(op,as);int ge=eigs_has_error();if(we!=ge)fail(src,"VM/export error status differs");else if(we){if(!wk||!eigs_last_error_kind()||strcmp(wk,eigs_last_error_kind()))fail(src,"error kind differs");if(!wm||!eigs_last_error_message()||strcmp(detail(wm),detail(eigs_last_error_message())))fail(src,"error message differs");}else{EigsValue*g=slot_to_value(gs);char*ws=value_to_string(w),*gt=value_to_string(g);if(w->type!=g->type)fail(src,"result kind differs");if(!values_equal(w,g)&&strcmp(ws,"nan"))fail(src,"result value differs");if(strcmp(ws,gt))fail(src,"printed form differs");free(ws);free(gt);eigs_value_release(g);}slot_decref(gs);slot_decref(as);eigs_clear_error();
done: free(wk);free(wm);if(w)eigs_value_release(w);examined++;
}
/* #2531. The fixed table above still checks every route, including calls
 * shared by both sides. In the seeded row "examined" counts only operands
 * for which the interpreter bypasses the export. The separate "modeled"
 * count is for delegated cases with an answer known by construction. */
static uint32_t state;

/* xorshift32 keeps the seed reproducible across libc implementations. */
static uint32_t draw(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static void numeric_pairs(const char *a, const char *b) {
    compare_binary(EIGS_OP_ADD, a, b, "+");
    compare_binary(EIGS_OP_SUB, a, b, "-");
    compare_binary(EIGS_OP_MUL, a, b, "*");
    compare_binary(EIGS_OP_EQ, a, b, "==");
    compare_binary(EIGS_OP_NE, a, b, "!=");
    compare_binary(EIGS_OP_LT, a, b, "<");
    compare_binary(EIGS_OP_LE, a, b, "<=");
    compare_binary(EIGS_OP_GT, a, b, ">");
    compare_binary(EIGS_OP_GE, a, b, ">=");
}

/* Source map at ec678c5e, src/vm.c (the macro names survive line moves):
 *   + - *  ARITH_FAST and INT_ARITH, 2241-2293 (vm_int_arith shared)
 *   / //  DIV and IDIV, 2318-2328 delegate, excluded here.
 *   %  MOD, 2330-2339 bypasses the export for two SMIs with nonzero
 *      divisor (vm_int_mod shared). All other pairs delegate.
 *   & | ^ << >>  INT_BINOP_R, 2343-2361 (eigs_bit_shift shared)
 *   - not ~  NEG, NOT and BNOT, 2365-2408 (slot_truthy shared)
 *   == != < <= > >=  GENERIC_CMP, 2418-2439 (two SMIs or two floats)
 * The operands below take those inline routes. No mixed-number or boxed
 * comparisons. Wide multiplication still uses INT_ARITH. Always run with
 * the JIT off so this classification is about interpreter dispatch. */
static void numbers(int *ints, int *floats) {
    char a[64], b[64];
    int before = examined;
    snprintf(a, sizeof a, "%d", (int)(draw() % 2000001) - 1000000);
    snprintf(b, sizeof b, "%d", (int)(draw() % 161) - 80);
    numeric_pairs(a, b);
    /* Keep the draw stream and the other operators' zero cases intact. */
    compare_binary(EIGS_OP_MOD, a, strcmp(b, "0") ? b : "1", "%");
    compare_binary(EIGS_OP_BAND, a, b, "&");
    compare_binary(EIGS_OP_BOR, a, b, "|");
    compare_binary(EIGS_OP_BXOR, a, b, "^");
    compare_binary(EIGS_OP_SHL, a, b, "<<");
    compare_binary(EIGS_OP_SHR, a, b, ">>");
    compare_unary(EIGS_OP_NEG, a, "-");
    compare_unary(EIGS_OP_NOT, a, "not ");
    compare_unary(EIGS_OP_BNOT, a, "~");

    /* Vary bit length over small and boxed integers without overflowing
     * the product. Generate the two halves in a defined order. */
    uint64_t bits = (uint64_t)draw() << 32;
    bits |= draw();
    uint64_t mask = (UINT64_C(1) << (1 + draw() % 61)) - 1;
    snprintf(a, sizeof a, "%" PRIu64, bits & mask);
    snprintf(b, sizeof b, "%u", 1 + draw() % 3);
    compare_binary(EIGS_OP_MUL, a, b, "*");
    *ints += examined - before;

    before = examined;
    snprintf(a, sizeof a, "%d.25", (int)(draw() % 20001) - 10000);
    snprintf(b, sizeof b, "%d.75", (int)(draw() % 20001) - 10000);
    numeric_pairs(a, b);
    /* Every nonzero binary64 mantissa with exponent zero is subnormal. */
    snprintf(a, sizeof a, "(f64_from_bits of %" PRIu64 ")",
             1 + bits % ((UINT64_C(1) << 52) - 1));
    compare_unary(EIGS_OP_NEG, a, "-");
    *floats += examined - before;
}

/* In src/vm.c:2295-2300 and 2427-2431, string + and nonnumeric ==/!=
 * delegate to the export. Use independent ASCII vectors as the model.
 * Each maps injectively to a string, list of ints, dict of index to int
 * or flat buffer. Equal inputs build distinct allocations. */
enum Model { STRING, LIST, DICT, BUFFER, MODEL_COUNT };
static const char *const kinds[] = {"string", "list", "dict", "buffer"};

static Value *build_vector(enum Model kind, const char *s) {
    int n = (int)strlen(s);
    if (kind == STRING) return make_str(s);
    Value *v = kind == LIST ? make_list(n) :
               kind == DICT ? make_dict(n) : eigs_value_new_buffer(n);
    for (int i = 0; i < n; i++) {
        if (kind == LIST) list_append_owned(v, make_int(s[i]));
        else if (kind == DICT) {
            char key[16];
            snprintf(key, sizeof key, "%d", i);
            dict_set_owned(v, key, make_int(s[i]));
        } else if (eigs_value_buffer_set(v, i, s[i]) != 0) {
            fail("buffer", "setup failed");
        }
    }
    return v;
}

enum { MAX_SIZE = 16 };
static void model_pair(enum Model kind, const char *a, const char *b, int *count) {
    EigsSlot x = slot_from_value(build_vector(kind, a));
    EigsSlot y = slot_from_value(build_vector(kind, b));
    char label[96];
    snprintf(label, sizeof label, "%s [%s] [%s]", kinds[kind], a, b);
    int equal = strcmp(a, b) == 0;
    for (int ne = 0; ne < 2; ne++) {
        EigsSlot r = eigs_op_binary(ne ? EIGS_OP_NE : EIGS_OP_EQ, x, y);
        if (eigs_has_error() || !slot_is_bool(r) || slot_as_bool(r) != (equal ^ ne))
            fail(label, ne ? "wrong !=" : "wrong ==");
        slot_decref(r);
        (*count)++;
    }
    if (kind == STRING) {
        char expected[2 * MAX_SIZE + 1];
        snprintf(expected, sizeof expected, "%s%s", a, b);
        EigsSlot r = eigs_op_binary(EIGS_OP_ADD, x, y);
        Value *v = slot_to_value(r);
        const char *got = eigs_value_as_string(v);
        if (eigs_has_error() || !got || strcmp(got, expected) != 0)
            fail(label, "wrong +");
        val_decref(v);
        slot_decref(r);
        (*count)++;
    }
    slot_decref(x);
    slot_decref(y);
    eigs_clear_error();
}

static int seeded(uint32_t seed) {
    int ints = 0, floats = 0, counts[MODEL_COUNT] = {0}, modeled = 0;
    state = seed;
    for (int i = 0; i < 128; i++) numbers(&ints, &floats);
    for (int rep = 0; rep < 8; rep++) {
        for (int len = 0; len <= MAX_SIZE; len++) {
            char a[MAX_SIZE + 1], b[MAX_SIZE + 1];
            for (int i = 0; i < len; i++) a[i] = 'a' + draw() % 26;
            a[len] = 0;
            memcpy(b, a, len + 1);
            if (len) {
                int j = draw() % len;
                b[j] = b[j] == 'z' ? 'a' : b[j] + 1;
            } else {
                b[0] = 'a' + draw() % 26;
                b[1] = 0;
            }
            for (enum Model k = STRING; k < MODEL_COUNT; k++) {
                model_pair(k, a, a, &counts[k]);
                model_pair(k, a, b, &counts[k]);
            }
        }
    }
    if (!ints) fail("int", "zero cases");
    if (!floats) fail("float", "zero cases");
    for (int k = 0; k < MODEL_COUNT; k++) {
        if (!counts[k]) fail(kinds[k], "zero cases");
        modeled += counts[k];
    }
    if (failed) return 1;
    printf("PASS: seeded operator exports seed=%" PRIu32 " examined=%d modeled=%d\n",
           seed, examined, modeled);
    return 0;
}

int main(int argc, char **argv) {
 EigsState *st = eigs_open();
 if (!st) return 2;
 const char bytes[] = {'a', 0, 'b'};
 EigsValue *binary = eigs_value_new_string_len(bytes, sizeof bytes);
 size_t size = 0;
 const char *data = eigs_value_as_string_len(binary, &size);
 if (!data || size != sizeof bytes || memcmp(data, bytes, size) || eigs_value_as_string(binary))
     fail("embed", "binary string round trip");
 eigs_value_release(binary);
 if (argc > 1) {
     char *end = NULL;
     errno = 0;
     unsigned long seed = strtoul(argv[1], &end, 10);
     int status = 2;
     if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '9' && !*end &&
         !errno && seed && seed <= UINT32_MAX)
         status = seeded((uint32_t)seed);
     eigs_close(st);
     return status;
 }
 EigsValue*setup=eigs_eval_string("define fnv(x) as:\n    return x\n");if(eigs_has_error()){fprintf(stderr,"FAIL: setup: %s\n",eigs_last_error_message());return 2;}eigs_value_release(setup);
 EigsOperator ops[]={EIGS_OP_ADD,EIGS_OP_SUB,EIGS_OP_MUL,EIGS_OP_DIV,EIGS_OP_IDIV,EIGS_OP_MOD,EIGS_OP_BAND,EIGS_OP_BOR,EIGS_OP_BXOR,EIGS_OP_SHL,EIGS_OP_SHR,EIGS_OP_EQ,EIGS_OP_NE,EIGS_OP_LT,EIGS_OP_GT,EIGS_OP_LE,EIGS_OP_GE};const char*toks[]={"+","-","*","/","//","%","&","|","^","<<",">>","==","!=","<",">","<=",">="};
 for(size_t k=0;k<sizeof ops/sizeof ops[0];k++)for(size_t i=0;i<GENERIC_OPERAND_COUNT;i++)for(size_t j=0;j<GENERIC_OPERAND_COUNT;j++)compare_binary(ops[k],generic_operands[i],generic_operands[j],toks[k]);
 EigsOperator un[]={EIGS_OP_NEG,EIGS_OP_NOT,EIGS_OP_BNOT};const char*ut[]={"-","not ","~"};for(size_t k=0;k<3;k++)for(size_t i=0;i<GENERIC_OPERAND_COUNT;i++)compare_unary(un[k],generic_operands[i],ut[k]);
 eigs_close(st);if(failed)return 1;printf("PASS: generic operator exports strict=%s examined=%d\n",getenv("EIGS_STRICT")?getenv("EIGS_STRICT"):"unset",examined);return 0;}
