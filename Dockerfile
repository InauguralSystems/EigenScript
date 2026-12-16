# EigenScript runtime image.
#
# Two-stage build: a builder stage compiles the binary + LSP against the
# Debian toolchain, the runtime stage ships only the artifacts + stdlib
# on debian:stable-slim. The image mirrors `make install PREFIX=/usr/local`
# so paths line up with the Homebrew tap and the manual install path.
#
# Default build is the slim release (no HTTP / net / db extensions),
# matching the `eigenscript-linux-x86_64` release artifact.

# CI can fetch the identical pinned manifest through a registry mirror.
ARG DEBIAN_REGISTRY=
FROM ${DEBIAN_REGISTRY}debian:stable-slim@sha256:a64d9dbf633e2a2503afac76be521dc25d9b5765150b30d31a3914d4ae969cab AS builder

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        build-essential \
        python3 \
        ca-certificates \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN make install PREFIX=/out CC=gcc

FROM ${DEBIAN_REGISTRY}debian:stable-slim@sha256:a64d9dbf633e2a2503afac76be521dc25d9b5765150b30d31a3914d4ae969cab

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        ca-certificates \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --create-home --shell /bin/bash eigen

COPY --from=builder /out/bin/eigenscript  /usr/local/bin/eigenscript
COPY --from=builder /out/bin/eigenlsp     /usr/local/bin/eigenlsp
COPY --from=builder /out/lib/eigenscript  /usr/local/lib/eigenscript
COPY --from=builder /src/LICENSE /usr/share/doc/eigenscript/LICENSE

USER eigen
WORKDIR /work

ENTRYPOINT ["/usr/local/bin/eigenscript"]
CMD ["--version"]
