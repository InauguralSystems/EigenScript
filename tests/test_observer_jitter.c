/* Compare the public numeric predicates to the generated steps, before
 * rounding at the binding's offset. Each seed replays all four jitters. */
#include "eigenscript.h"
#include "eigs_embed.h"
#include "value_slot.h"

#define LEVELS 4
static const double jitter[LEVELS] = {0, 1e-10, 1e-9, 1e-8};
static const double margin = 1e-6;
typedef struct {
    int n;
    double offset, amp;
    int alternate, settlement;
} Config;
static const Config configs[] = {
    {10, 0, 1e-4, 0, 0},
    {15, 1, -1e-4, 1, 0},
    {20, 1000, 1e-4, 1, 0},
    {20, 0, -1e-4, 0, 0},
    {10, 1, 1e-5, 0, 1},
};
typedef struct {
    double r, m, w, phase;
    unsigned seed;
} Window;
typedef struct {
    double rho;
    int diverging, settled;
    const char *report;
} Result;

static double uniform(unsigned *state) {
    *state = (1664525u * *state + 1013904223u) & 0xffffffffu;
    return (*state + 0.5) / 4294967296.0;
}

static Result observe(Config c, Window p, int level) {
    ObserverSlot slot = {0};
    double x = c.offset, sums[2] = {0};
    unsigned state = (p.seed * 7919u + 12345u) % 2147483648u;
    observer_slot_record_num(&slot, slot_from_f64(x));
    for (int k = 0; k < c.n; ++k) {
        double u;
        if (c.alternate) {
            u = 2 * uniform(&state) - 1;
        } else {
            state = ((state % 1048576u) * 1103515245u + 12345u + state / 7) % 2147483648u;
            u = state / 1073741824.0 - 1;
        }
        double step = c.amp * pow(p.r, k) * (1 + p.m * cos(p.w * k + p.phase))
                      * (1 + jitter[level] * u);
        if (c.settlement && !(fabs(step / x) < 0.001)) {
            fprintf(stderr, "settlement step too large at seed %u k=%d\n", p.seed, k);
            exit(1);
        }
        if (k >= c.n - 10) sums[k >= c.n - 5] += step;
        x += step;
        observer_slot_record_num(&slot, slot_from_f64(x));
    }
    Result result = {sums[1] / sums[0], observer_slot_diverging(&slot),
                     observer_slot_stable(&slot) || observer_slot_converged(&slot),
                     observer_slot_report(&slot)};
    observer_slot_dispose(&slot);
    return result;
}

static int failures;
static void fail(const char *name, int id, Window p, int j, Result v) {
    if (++failures <= 10)
        fprintf(stderr, "%s config=%d seed=%u r=%.17g m=%.17g w=%.17g phase=%.17g "
                "j=%g rho=%.17g report=%s diverging=%d settled=%d\n",
                name, id, p.seed, p.r, p.m, p.w, p.phase, jitter[j], v.rho,
                v.report, v.diverging, v.settled);
}

static void pins(void) {
    Window original = {0.97, 0.84, 0.034, 3.9269908169872414, 1};
    Window growth = {1.01, 0.3, 0.034, 0.23907147117484934, 1};
    Window band = {0.99, 0.3, 0.034, 4.516039439535327, 1};
    Window deep = {0.9514699217770248, 0.9886628169286996, 0.01971192230903626,
                   3.7775320111773905, 1};
    for (int j = 0; j < LEVELS; ++j) {
        Result v = observe(configs[0], growth, j);
        if (!v.diverging || v.rho < 1 + margin) fail("G pin", 0, growth, j, v);
        v = observe(configs[0], original, j);
        if (strcmp(v.report, "moving")) fail("original", 0, original, j, v);
        /* The band has no required verdict. Deep modulation lies outside D. */
        v = observe(configs[0], deep, j);
        printf("j=%g band=%s excluded m>0.93=%s\n", jitter[j],
               observe(configs[0], band, j).report, v.report);
        if (strcmp(v.report, j < 2 ? "moving" : "diverging"))
            fail("excluded example", 0, deep, j, v);
    }
}

static void cell(int id, char bin, double lo, double hi) {
    Config c = configs[id];
    int count = 0, eligible = 0, rising = 0, settled = 0, exact = 0;
    int excluded[LEVELS] = {0}, flips[LEVELS] = {0};
    int edge = bin == 'E';
    for (unsigned seed = 1; seed <= (edge ? 5100u : 2100u); ++seed) {
        unsigned state = seed * 2654435761u;
        Window p;
        p.seed = seed;
        p.r = lo + (hi - lo) * uniform(&state);
        p.m = edge ? 0.6 + 0.25 * uniform(&state) : 0.05 + 0.8 * uniform(&state);
        p.w = edge ? 0.012 + 0.030 * uniform(&state) : 0.005 * exp(log(400) * uniform(&state));
        p.phase = edge ? 3.4 + 1.4 * uniform(&state) : 2 * acos(-1) * uniform(&state);

        int base = 0, all_valid = 1, all_rising = 1, all_settled = 1;
        for (int j = 0; j < LEVELS; ++j) {
            Result v = observe(c, p, j);
            if (!j) base = v.diverging;
            flips[j] += v.diverging != base;
            if (fabs(v.rho - 1) < margin) {
                ++excluded[j];
                all_valid = 0;
                continue;
            }
            all_rising &= v.rho >= 1 + margin;
            all_settled &= v.settled;
            if ((bin == 'D' || edge) && v.diverging) fail("D", id, p, j, v);
            if (bin == 'G') {
                if (v.rho >= 1 && v.settled)
                    fail(c.settlement ? "G settlement" : "G settled", id, p, j, v);
                if (v.rho >= 1 + margin && !v.diverging) fail("G", id, p, j, v);
            }
        }
        ++count;
        exact += base;
        eligible += all_valid;
        rising += all_valid && all_rising;
        settled += all_valid && all_settled;
    }
    printf("%c [%g,%g] config=%d windows=%d eligible=%d rising=%d settled=%d exact-diverging=%d "
           "excluded=%d/%d/%d/%d flips=%d/%d/%d\n", bin, lo, hi, id, count, eligible, rising,
           settled, exact, excluded[0], excluded[1], excluded[2], excluded[3],
           flips[1], flips[2], flips[3]);
    if ((bin != 'B' && eligible < (edge ? 5000 : 2000)) ||
        (bin == 'G' && rising < 1000) ||
        (bin == 'D' && c.settlement && 2 * settled < eligible)) {
        fprintf(stderr, "%c config=%d coverage floor missed\n", bin, id);
        ++failures;
    }
}

/* Falling and rising cosine arcs bracket both targets. Keep the outer
 * endpoint so rounding cannot move the probe into the excluded interval. */
static void mean_edge(void) {
    int hits = 0;
    for (unsigned seed = 1; seed <= 8; ++seed) {
        Window p = {1.0 + 0.002 * seed, 0.5, 0.2, 0, seed};
        for (int j = 0; j < LEVELS; ++j) {
            for (int side = -1; side <= 1; side += 2) {
                double lo = 0, hi = acos(-1), target = 1 + side * (margin + 1e-14);
                for (int i = 0; i < 48; ++i) {
                    p.phase = (lo + hi) / 2;
                    if (observe(configs[0], p, j).rho < target) lo = p.phase;
                    else hi = p.phase;
                }
                p.phase = side < 0 ? lo : hi;
                Result v = observe(configs[0], p, j);
                if (fabs(v.rho - target) > 1e-12 || fabs(v.rho - 1) < margin ||
                    v.diverging != (side > 0))
                    fail("mean edge", 0, p, j, v);
                else ++hits;
            }
        }
    }
    printf("mean edge hits=%d\n", hits);
    if (hits < 8 * 2 * LEVELS) ++failures;
}

int main(void) {
    EigsState *state = eigs_open();
    if (!state) return 2;
    pins();
    for (int id = 0; id < (int)(sizeof configs / sizeof configs[0]); ++id) {
        cell(id, 'D', 0.90, 0.96);
        cell(id, 'G', 1, 1.5);
        /* Slow growth can masquerade as settlement at a nonzero offset. */
        if (configs[id].settlement) cell(id, 'G', 1, 1.02);
        cell(id, 'B', 0.96, 1);
    }
    cell(0, 'E', 0.95, 0.96);
    mean_edge();
    eigs_close(state);
    printf("observer jitter failures=%d\n", failures);
    return failures != 0;
}
