# Shared dev + CI image for EigenScript.
#
# Single source of truth: this is the image `.devcontainer/devcontainer.json`
# opens in Codespaces AND the image `ci.yml`'s Linux legs run inside
# (`container:`). So "builds in my Codespace" and "passes CI" cannot drift —
# they execute the same toolchain on the same base OS.
#
# NOTE: this is a *dev/build* environment, not a runtime image. The runtime
# image (a slim, artifact-only release) is the separate top-level `Dockerfile`
# published by `.github/workflows/docker.yml`. Keep the two distinct.
#
# Base mirrors the runtime image family (debian stable). Built linux/amd64 so
# the copy-and-patch JIT (src/jit.c is __x86_64__-gated) is actually exercised
# rather than silently falling back to the interpreter.
#
# Pinned by digest (#1777). The required `observer oracle (floor)` check builds
# the v0.46.0 anchor with this image's gcc and libm and requires the anchor's
# verdicts to equal tools/observer_oracle/floor.json. A floating tag would let a
# Debian point release move a verdict under every merge-queue candidate at
# once. Dependabot (.github/dependabot.yml, docker) proposes each new digest as
# its own PR, and that PR's floor run shows whether the new toolchain moves a
# verdict.
FROM debian:stable@sha256:a32b8984739287d78c4783b0825bdaaad187d157b16a98e0c0c5e5f2675d81fa

ENV DEBIAN_FRONTEND=noninteractive

# Dep union across every CI leg:
#   build-essential  -> gcc, make, binutils (objdump for JIT disassembly)
#   clang            -> the second compiler in the build matrix
#   libpq-dev        -> `make full` / build.sh full (ext_db.c, -lpq)
#   postgresql-client-> psql, for poking the devcontainer's db sidecar
#   python3          -> tests/test_doc_examples.py (suite section [89])
#   python3-yaml     -> TWO independent YAML-oracle gates need it, and each
#                       one taking a silent SKIP without it has already cost
#                       a real incident:
#                       (a) tools/workflow_yaml_check.sh, the loader behind
#                           suite section [99zd]. Without PyYAML that gate is
#                           red, not a skip: a lane that never loaded the
#                           workflows is the failure it exists to catch.
#                       (b) tools/_extract_runcmd.py's YAML oracle. Its
#                           --selftest cross-checks the hand-rolled
#                           block-scalar reader against yaml.safe_load;
#                           without PyYAML that whole floor took an
#                           all-or-nothing SKIP and a planted key rename was
#                           GREEN on the merge-gating lane (critic r8 ledger
#                           3, measured on CI job 106492225359).
#   gdb              -> the JIT debugging workflow (see CLAUDE.md)
#   curl             -> exercising the http extension by hand
#   procps           -> sysctl in CI setup steps
#   musl-tools       -> musl-gcc, the second conforming libc header set the
#                       freestanding gate compiles the profile against
#                       (tools/freestanding_check.sh, #1985)
#   qemu-user/ziglang-> execute the RISC-V mini-libc fenv differential against
#                       zig's target musl (#1983)
#   SDL2_ttf/DejaVu   -> proportional-font render checks in the gfx lane
#   valgrind         -> Memcheck (`valgrind` job) and Cachegrind (`bench` job),
#                       baked in so neither fetches packages at start (#2341)
#   libc6-dbg        -> the loader symbols Memcheck needs; Debian's valgrind
#                       Depends on it, named so the contract is visible here
#   (GNU time, /usr/bin/time, comes from install_release_test_dependencies.sh)
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        build-essential \
        clang \
        ca-certificates \
        git \
        libpq-dev \
        zlib1g-dev \
        postgresql-client \
        python3 \
        python3-pip \
        python3-yaml \
        gdb \
        curl \
        procps \
        musl-tools \
        qemu-user \
        valgrind \
        libc6-dbg \
 && rm -rf /var/lib/apt/lists/*

RUN python3 -m pip install --break-system-packages ziglang==0.17.0

# Release-suite dependencies have one source for this CI image and native
# release runners. COPY is relative to the repository-root build context.
COPY tools/install_release_test_dependencies.sh /usr/local/bin/
RUN bash /usr/local/bin/install_release_test_dependencies.sh linux \
 && rm -rf /var/lib/apt/lists/*

COPY tools/install_ci_actionlint.sh /tmp/install_ci_actionlint.sh
RUN bash /tmp/install_ci_actionlint.sh /usr/local/bin && rm /tmp/install_ci_actionlint.sh

WORKDIR /workspaces/EigenScript
