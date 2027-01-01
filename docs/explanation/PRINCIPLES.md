# EigenScript principles

The rules every design decision is checked against. When a decision issue,
PR or review cites one, it cites it by name. A principle changes only by an
explicit decision recorded in an issue, never by drift.

## 0. One novel thing, deterministic replay, standard everywhere else

**EigenScript is for AI first, and usable by humans too.** Its first users are AI agents that write, run and
verify code, and nothing in it may stop a person from reading or writing it. That is why the standard parts stay
standard (an agent's instincts come from the frontier languages, so every divergence is a trap it walks into),
why a wrong result must be loud (an agent trusts a clean exit), and why the novel parts measure and replay (an
agent cannot watch a debugger). (owner, 2026-10-19)

These are the owner's decisions; everything below elaborates them. EigenScript has **one novel thing: the
observer**, i.e. measurement as a language primitive. Its signal is distance |Δv|, not entropy (#1758 O1, on
the oracle's measurement, #1667), and observation is opt-in by asking: a binding is observed when the program
interrogates it (#1667). **Deterministic replay** (the trace tape) is a product guarantee (principle 3).
**Everything else is standard**: where mature languages agree, EigenScript does what they do (principle 1).
Owner intent lives in this file, in `kind:decision` issues and in the language contract. A design found only in
the code is not owner intent (principle 8). (2026-10-07)

## 1. Best practice by default; depart only by measurement

For any question mature languages have already answered, their consensus is
the default. EigenScript departs from it only where a measurement shows our
approach is better, and the measurement is recorded where the decision is.
A departure without one reverts to the default. This applies to what makes
EigenScript different (the observer, the trace tape) as much as to anything
else: those stay because measurement shows they earn their place.
(#1286)

**A standard answer sits behind one seam, so the next standard answer is a
swap, not a rebuild.** Standard answers change: cryptography under quantum
computers or a P=NP proof, a font rasterizer, a codec, a protocol version. A
consumer depends on the seam (one module, one builtin family, one file format
reader), never on the answer's internals, and the seam is the unit its oracle
tests. A swap that keeps the seam's contract then changes one place and
reruns one oracle; a change to the contract itself (protocol, format or
observable behavior) still needs consumer validation and migration under §6.
This is modularity in Parnas's original sense ("On the Criteria To Be Used in
Decomposing Systems into Modules", 1972): hide each decision likely to change
behind its own module. (owner, 2026-11-03)

## 2. No silent wrong answers

A result that is wrong must be loud. A builtin that cannot do what was asked
raises; it does not return a plausible default. Loss of precision, a
wrong-typed argument quietly treated as zero, a value that changed meaning
under the program: each is a bug even when nothing crashes. A loud failure
is never traded for a quiet one. (#975)

## 3. Determinism is a guarantee with a stated boundary

Same program, same inputs and same tape give the same output, on every
execution tier. Every source of nondeterminism is either recorded on the
tape or visible in the source; no capability bypasses the tape. Where
determinism ends (thread scheduling, for one) the language says so rather
than leaving it implicit. (#1287)

## 4. A small core; everything else a package

`lib/` holds what the language needs to be usable and what the runtime's
own guarantees depend on. Domain libraries are free packages, versioned
independently, so the core stays small and consistent and the libraries
can move faster than the language. (#1286)

## 5. Checks are anchored outside the system, narrow, and few

A deterministic check that is wrong is wrong every time, with full
confidence, so a check is trusted only when it is anchored to something
outside itself: the real target, the real CI, a real consumer, or a
structural guarantee that makes the failure impossible. A check is narrow
enough to audit by reading. It proves it fires once, when it is written or
changed; it is not re-proven by a permanent check of the check. A new check
must be correct, likely enough to catch real problems to be worth its cost,
and precise (the criteria of Go's vet). (#1275)

## 6. Semantics settle before the first outside user

EigenScript is pre-v1, and v1 follows real users, not a date. While we are
the only users, changing the language is free, so the founding decisions
(numbers, absence, booleans, strings, concurrency, versioning) are settled
now. Once someone outside depends on a behavior, changing it needs a
migration path. (#1286)

## 7. Every piece of work states when it is done

An issue, a PR and an experiment each carry a checklist someone else could
verify. An issue that cannot state one is several issues. An experiment
records its targets, thresholds and predictions before it runs, and a
threshold changed after the run makes a new experiment. (#1287)

## 8. The design in the tree is a hypothesis

Most of this code was designed by earlier AI sessions on much older models,
and nothing is frozen by compatibility yet. A decision found in the tree
carries no authority from seniority. When a design looks forced, ask
whether it is a law (language semantics, an external contract) or a
decision, and price the alternative. Gaps go upstream as issues; they are
not worked around silently. (See CLAUDE.md.)

## 9. It runs on a small machine

Keep EigenScript usable on modest hardware. State the workload and the
resource budget a feature, tool or test requires. Preserve the limits
that reproduce a bug or define a supported target. A development machine's
capacity does not set a minimum for users. (owner, 2026-12-29)

Compare runs of the same workload under the same conditions. Record
peak memory and check for leaks, growth across repeated runs and swapping.
If a runner stops a test early, report which limit it hit and what remains
unverified. Run heavy checks on a machine that can exercise the full budget.

