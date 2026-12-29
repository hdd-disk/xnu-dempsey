#!/bin/sh
#
# Build a Linux toolchain that can build this XNU tree, including the
# Mach-O link.
#
#	sh build-linux-toolchain.sh [prefix]
#
# The default prefix is /tmp/xnu-toolchain. Everything is downloaded into
# the cache directory, which lives outside the tree.
#
# The pieces are:
#
#	clang, as, ar, nm, strip, otool   LLVM from the distribution packages
#	mig                              Apple's Mach Interface Generator, the
#	                                cross platform port
#	tcsh                             the shell that "doconf" needs
#	ld                               Apple's ld64, from the cctools port,
#	                                which is the only Mach-O linker that
#	                                handles 32 bit ARM
#
# The build of the tree then runs with:
#
#	export PATH=$PREFIX/bin:$PATH
#	export XCRUN=$PREFIX/bin/xcrun
#	export LD_LIBRARY_PATH=$PREFIX/lib
#	make TARGET_CONFIGS="debug arm MSM8226_DEMPSEY" \
#		OBJROOT=$PREFIX/build \
#		PRIVSTUB_SCRIPT=$PWD/tools/linux-toolchain/mkprivstub.sh \
#		PRIVSTUB_OBJ=$PREFIX/build/DEBUG_ARM_MSM8226_DEMPSEY/privstub.o \
#		NM=$PREFIX/root/usr/lib/llvm-19/bin/llvm-nm
#
set -e

PREFIX=${1:-/tmp/xnu-toolchain}
HERE=$(cd "$(dirname "$0")" && pwd)
CACHE=${XNU_TOOLCHAIN_CACHE:-/tmp/xnu-toolchain-cache}
LLVM_VER=${LLVM_VER:-19}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}

LIBTAPI_REPO=https://github.com/tpoechtrager/apple-libtapi
CCTOOLS_REPO=https://github.com/tpoechtrager/cctools-port

mkdir -p "$CACHE"
mkdir -p "$PREFIX/root"

echo "== the packages =="
cd "$CACHE"
for p in clang-$LLVM_VER lld-$LLVM_VER llvm-$LLVM_VER libllvm$LLVM_VER \
	libclang-cpp$LLVM_VER libclang-common-$LLVM_VER-dev tcsh \
	libblocksruntime-dev libblocksruntime0; do
	[ -f "$p"_*.deb ] || apt-get download "$p" >/dev/null 2>&1 || true
done
for d in ./*.deb; do
	[ -f "$d" ] || continue
	dpkg-deb -x "$d" "$PREFIX/root/"
done

echo "== Apple's TAPI library =="
cd "$CACHE"
if [ ! -d apple-libtapi ]; then
	git clone --depth 1 "$LIBTAPI_REPO" apple-libtapi
fi
cd apple-libtapi
INSTALLPREFIX="$PREFIX" ./build.sh >/dev/null
INSTALLPREFIX="$PREFIX" ./install.sh >/dev/null

echo "== a minimal dispatch for the cctools build =="
# The cctools configure wants a libdispatch. The real one is not packaged
# for this distribution, and ld64 only needs dispatch_once and a few
# queue calls, so a serial implementation is enough.
mkdir -p "$PREFIX/root/usr/include/dispatch"
cat > "$PREFIX/root/usr/include/dispatch/dispatch.h" <<'EOF'
#ifndef _XNU_STUB_DISPATCH_H_
#define _XNU_STUB_DISPATCH_H_
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef intptr_t dispatch_once_t;
typedef void (^dispatch_block_t)(void);
typedef void (^dispatch_block_t_index)(size_t);
typedef void *dispatch_queue_t;
typedef void *dispatch_queue_global_t;
typedef void *dispatch_group_t;
#define DISPATCH_APPLY_AUTO ((size_t)0)
#define DISPATCH_QUEUE_SERIAL ((void *)0)
#define DISPATCH_QUEUE_PRIORITY_HIGH 2
#define DISPATCH_TIME_FOREVER (~0ull)
void dispatch_once(dispatch_once_t *predicate, dispatch_block_t block);
void dispatch_apply(size_t iterations, size_t flags, dispatch_block_t_index block);
dispatch_queue_t dispatch_queue_create(const char *label, void *attr);
dispatch_queue_global_t dispatch_get_global_queue(long priority, unsigned long flags);
void dispatch_sync(dispatch_queue_t queue, dispatch_block_t block);
void dispatch_release(void *object);
dispatch_group_t dispatch_group_create(void);
void dispatch_group_async(dispatch_group_t group, dispatch_queue_t queue, dispatch_block_t block);
long dispatch_group_wait(dispatch_group_t group, unsigned long long timeout);
#ifdef __cplusplus
}
#endif
#endif
EOF
cat > "$CACHE/dispatch_stub.c" <<'EOF'
#include <dispatch/dispatch.h>
#include <stddef.h>
void dispatch_once(dispatch_once_t *p, dispatch_block_t b) { if (!*p) { *p = 1; b(); } }
void dispatch_apply(size_t n, size_t f, dispatch_block_t_index b) { (void)f; for (size_t i = 0; i < n; i++) b(i); }
dispatch_queue_t dispatch_queue_create(const char *l, void *a) { (void)l; (void)a; return (dispatch_queue_t)(uintptr_t)1; }
dispatch_queue_global_t dispatch_get_global_queue(long p, unsigned long f) { (void)p; (void)f; return (dispatch_queue_global_t)(uintptr_t)1; }
void dispatch_sync(dispatch_queue_t q, dispatch_block_t b) { (void)q; b(); }
void dispatch_release(void *o) { (void)o; }
dispatch_group_t dispatch_group_create(void) { return (dispatch_group_t)(uintptr_t)1; }
void dispatch_group_async(dispatch_group_t g, dispatch_queue_t q, dispatch_block_t b) { (void)g; (void)q; b(); }
long dispatch_group_wait(dispatch_group_t g, unsigned long long t) { (void)g; (void)t; return 0; }
EOF
"$PREFIX/root/usr/lib/llvm-$LLVM_VER/bin/clang" -fblocks -shared -fPIC \
	-I"$PREFIX/root/usr/include" \
	-o "$PREFIX/root/usr/lib/x86_64-linux-gnu/libdispatch.so" \
	"$CACHE/dispatch_stub.c" \
	-L"$PREFIX/root/usr/lib/x86_64-linux-gnu" -lBlocksRuntime

echo "== cctools and ld64 =="
cd "$CACHE"
if [ ! -d cctools-port ]; then
	git clone --depth 1 "$CCTOOLS_REPO" cctools-port
fi
cd cctools-port/cctools
export PATH="$PREFIX/root/usr/lib/llvm-$LLVM_VER/bin:$PATH"
export LIBRARY_PATH="$PREFIX/root/usr/lib/x86_64-linux-gnu:$LIBRARY_PATH"
export LD_LIBRARY_PATH="$PREFIX/root/usr/lib/x86_64-linux-gnu:$LD_LIBRARY_PATH"
./configure --prefix="$PREFIX" --with-libtapi="$PREFIX" \
	CPPFLAGS="-I$PREFIX/root/usr/include" \
	CFLAGS="-I$PREFIX/root/usr/include" \
	LDFLAGS="-L$PREFIX/root/usr/lib/x86_64-linux-gnu" >/dev/null
make -j"$JOBS" >/dev/null
make install >/dev/null

echo "== the wrappers =="
sh "$HERE/setup.sh" "$PREFIX" >/dev/null

# The cctools installation brings a strip, otool, and ld64-real that
# understand Mach-O, and the linker itself.
cp "$PREFIX/bin/strip" "$PREFIX/bin/otool" "$PREFIX/bin/ld64-real" "$PREFIX/bin/" 2>/dev/null || true
cp "$PREFIX/root/usr/lib/x86_64-linux-gnu/libdispatch.so" \
   "$PREFIX/root/usr/lib/x86_64-linux-gnu/libBlocksRuntime.so"* "$PREFIX/lib/" 2>/dev/null || true

# The linker dispatches: the Mach-O targets need Apple's ld64, the host
# tools need the system linker.
cat > "$PREFIX/bin/ld" <<EOF
#!/bin/sh
# Apple's ld64 for the Mach-O targets, the system linker for the host tools.
# The driver tells them apart by the architecture it passes.
for a in "\$@"; do
	case "\$a" in
	-arch) exec "$PREFIX/bin/ld64-real" "\$@";;
	esac
done
exec /usr/bin/ld "\$@"
EOF
chmod +x "$PREFIX/bin/ld"

echo
echo "toolchain in $PREFIX"
echo "see README.md for how to build the tree with it"
