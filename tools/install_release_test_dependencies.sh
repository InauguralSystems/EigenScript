#!/usr/bin/env bash
# Test-only dependencies shared by the dev/CI image, native macOS CI, and the
# release artifact suite. Keep package policy here so those environments cannot
# acquire different answers. Builds install their link-time dependencies first.
set -euo pipefail

# The Makefile compatibility gate runs both the system make and GNU Make 3.81.
install_make381() (
    local work
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    cd "$work"
    curl -fsSL --retry 3 --connect-timeout 30 --max-time 120 \
        -o make-3.81.tar.gz https://ftp.gnu.org/gnu/make/make-3.81.tar.gz
    echo '16b77de9f013bcd536b7bc1efbe314223aedfe250f9063e33cbb4dfd347215a2  make-3.81.tar.gz' | sha256sum -c -
    tar -xzf make-3.81.tar.gz
    cd make-3.81
    # Current glibc still provides the glob interface, with a newer version.
    local file
    for file in configure glob/glob.c; do
        sed 's/_GNU_GLOB_INTERFACE_VERSION == GLOB_INTERFACE_VERSION/_GNU_GLOB_INTERFACE_VERSION >= GLOB_INTERFACE_VERSION/' "$file" > patched
        cat patched > "$file"
    done
    # glibc exports bsd_signal without its declaration in this build mode.
    # Select make's own sigaction implementation so current GCC can compile it.
    ac_cv_func_bsd_signal=no ./configure --disable-nls
    make -j2
    install -m 755 make /usr/local/bin/make-3.81
    /usr/local/bin/make-3.81 --version
)

# GNU timeout for Intel macOS (#2778). Homebrew ships no Intel macOS bottles
# (Tier 3; coreutils 9.12_1 has arm64 and Linux bottles only), and
# --force-bottle refuses rather than compile coreutils and openssl@4 from
# source. So on Intel this builds coreutils from the GNU release and keeps
# only timeout. The pin is the sha256 that both the GNU detached signature
# (gpgv against gnu-keyring.gpg, key 6C37DC12121A5006BC1DB804DF6FD971306037D9)
# and Homebrew's formula give for this tarball; a version bump re-checks both.
COREUTILS_VERSION=9.12
COREUTILS_SHA256=a480198559733e9b3da999e90543ac6f888a2caa544d8d664c5a1f17e528e210

# Sets timeout_dir to a directory holding the built timeout. No code from the
# tarball runs until its sha256 matches the pin.
build_gnu_timeout() {
    local root="${RUNNER_TEMP:-${TMPDIR:-/tmp}}/gnu-timeout"
    local name="coreutils-$COREUTILS_VERSION"
    local tarball="$root/$name.tar.xz" url got rc failure
    rm -rf "$root"
    mkdir -p "$root/bin"
    for url in "https://ftp.gnu.org/gnu/coreutils/$name.tar.xz" \
               "https://ftpmirror.gnu.org/coreutils/$name.tar.xz"; do
        # curl may start its last 120s attempt just before its 120s retry
        # deadline (which includes backoff). Both URLs take at most 480s:
        # 39m26s other work + 8m leaves 12m34s of the 60m dry-run job.
        # 6,704,996 bytes in 120s needs ~56 kB/s; the runner saw ~9.6 MB/s.
        if curl -fsSL --retry 3 --max-time 120 --retry-max-time 120 \
                --connect-timeout 30 --speed-limit 1024 --speed-time 30 \
                -o "$tarball" "$url" && [ -f "$tarball" ]; then
            got=$(shasum -a 256 "$tarball" | cut -d' ' -f1) || got=
            if [ "$got" = "$COREUTILS_SHA256" ]; then break; fi
            echo "$url: sha256 '$got' is not the pinned $COREUTILS_SHA256" >&2
            failure="$name: no verified tarball; refusing to build it"
        else
            failure="$name: download failed from both GNU URLs"
        fi
        rm -f "$tarball"
    done
    if [ ! -f "$tarball" ]; then
        echo "$failure" >&2
        exit 1
    fi
    echo "$name: sha256 $got matches the pin"
    tar -xf "$tarball" -C "$root"
    # The runner's bash is 3.2, where errexit does not stop the script when a
    # ( ... ) subshell fails, so the failure is checked here.
    if ! (cd "$root/$name" \
        && ./configure --quiet --disable-dependency-tracking --disable-nls \
               --without-openssl --without-libgmp --without-selinux \
        && make -s -j"$(sysctl -n hw.ncpu 2>/dev/null || echo 2)"); then
        echo "$name: configure or make failed" >&2
        exit 1
    fi
    cp "$root/$name/src/timeout" "$root/bin/timeout"
    # The built binary must enforce a limit, not only start: an expired limit
    # exits 124.
    "$root/bin/timeout" 10 true
    if "$root/bin/timeout" 1 sleep 5; then rc=0; else rc=$?; fi
    if [ "$rc" -ne 124 ]; then
        echo "$name: the built timeout exited $rc on an expired limit, want 124" >&2
        exit 1
    fi
    timeout_dir="$root/bin"
}

case "${1:-}" in
    make381)
        install_make381
        ;;
    linux)
        # time: GNU time, which suite section [70d] (#827 peak-RSS gate) needs.
        # Without it [70d] fails rather than skipping (hq#58); the dev image
        # lacked it, so that gate measured nothing in every container lane.
        apt-get update
        apt-get install -y --no-install-recommends \
            libsdl2-dev libsdl2-mixer-2.0-0 libsdl2-ttf-2.0-0 libsdl2-ttf-dev \
            fonts-dejavu-core xvfb xauth x11-utils xdotool \
            python3-pil zlib1g-dev time
        install_make381
        ;;
    macos)
        runner="${2:-}"
        case "$runner" in
            macos-15-intel) formula=llvm@18 ;;
            macos-latest) formula=llvm@22; brew install --force-bottle "$formula" ;;
            *) echo "unsupported macOS runner: $runner" >&2; exit 2 ;;
        esac
        # coreutils supplies timeout (or gtimeout), required by the gfx example
        # and sanitizer controls. Removing this provision makes the release
        # dry-run fail on macOS rather than deferring discovery to a tag cut.
        # Intel has no bottle, so it builds timeout itself (above, #2778).
        timeout_dir=
        if ! command -v timeout >/dev/null 2>&1 && ! command -v gtimeout >/dev/null 2>&1; then
            case "$runner" in
                macos-15-intel) build_gnu_timeout ;;
                *) brew install --force-bottle coreutils ;;
            esac
        fi
        brewbin="$(brew --prefix "$formula")/bin"
        test -x "$brewbin/clang"
        echo "PATH=${timeout_dir:+$timeout_dir:}$brewbin:$PATH" >> "$GITHUB_ENV"
        echo "EIGS_ASAN_GFX_CC=clang" >> "$GITHUB_ENV"
        ;;
    *) echo "usage: $0 make381 | linux | macos <macos-latest|macos-15-intel>" >&2; exit 2 ;;
esac
