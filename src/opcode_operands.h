#ifndef EIGENSCRIPT_OPCODE_OPERANDS_H
#define EIGENSCRIPT_OPCODE_OPERANDS_H

/* Shared bytecode operand layout. Include this after the header that defines
 * OpCode and OP_COUNT. Keeping the table header-only lets standalone walkers
 * (notably the JIT smoke builds) use the canonical layout without chunk.c. */

typedef enum {
    VR_RAW = 0,   /* count / kind / line / runtime-guarded slot — no bound */
    VR_CONST,     /* constant-pool index — any value type (OP_CONST push) */
    VR_NAME,      /* constant-pool index that must be an interned string */
    VR_FN,        /* index into nested functions[] */
    VR_JFWD,      /* forward jump: target = end_of_instruction + offset */
    VR_JBACK      /* backward jump: target = end_of_instruction - offset */
} VerifyRole;

typedef enum {
    OBS_CLASS_NONE, OBS_CLASS_READS, OBS_CLASS_WRITES, OBS_CLASS_DIAG
} ObserverClass;

typedef struct {
    VerifyRole role;
    uint8_t bytes;
} OpcodeOperand;

typedef struct {
    ObserverClass observer;
    OpcodeOperand operands[3];
} OpcodeInfo;

#define EIGS_ARG_NONE    { VR_RAW,   0 }
#define EIGS_ARG_RAW16   { VR_RAW,   2 }
#define EIGS_ARG_CONST16 { VR_CONST, 2 }
#define EIGS_ARG_NAME16  { VR_NAME,  2 }
#define EIGS_ARG_FN16    { VR_FN,    2 }
#define EIGS_ARG_JFWD16  { VR_JFWD,  2 }
#define EIGS_ARG_JBACK16 { VR_JBACK, 2 }
#define EIGS_ARG_RAW32   { VR_RAW,   4 }
#define EIGS_INFO(name, obs, a, b, c) \
    [OP_##name] = { OBS_CLASS_##obs, { EIGS_ARG_##a, EIGS_ARG_##b, EIGS_ARG_##c } },
static const OpcodeInfo opcode_info[OP_COUNT] = {
    EIGS_OPCODES(EIGS_INFO)
};
#undef EIGS_INFO
#undef EIGS_ARG_NONE
#undef EIGS_ARG_RAW16
#undef EIGS_ARG_CONST16
#undef EIGS_ARG_NAME16
#undef EIGS_ARG_FN16
#undef EIGS_ARG_JFWD16
#undef EIGS_ARG_JBACK16
#undef EIGS_ARG_RAW32

/* Only u16 operands have verifier roles. A standalone u32 line stamp
 * contributes to the instruction stride but needs no index validation. */
static inline int op_verify_operands(uint8_t op, VerifyRole roles[3]) {
    if (op >= OP_COUNT) return 0;
    const OpcodeOperand *args = opcode_info[op].operands;
    int n = 0;
    while (n < 3 && args[n].bytes == 2) {
        roles[n] = args[n].role;
        n++;
    }
    return n;
}

static inline int opcode_operand_bytes(uint8_t op) {
    if (op >= OP_COUNT) return -1;
    const OpcodeOperand *args = opcode_info[op].operands;
    return args[0].bytes + args[1].bytes + args[2].bytes;
}

#endif
