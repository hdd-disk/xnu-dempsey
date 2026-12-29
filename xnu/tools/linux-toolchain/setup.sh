#!/bin/sh
#
# Set up a Darwin-capable toolchain on Linux for building this XNU tree.
#
# The XNU build system expects the Apple tools: a clang that understands
# "-arch armv7", a Mach-O linker, mig and the cctools host programs. This
# script assembles them from packages and sources that can be fetched
# without root and puts small wrappers in place so that the build sees the
# Apple style command lines.
#
#	sh setup.sh [prefix]
#
# The default prefix is /tmp/xnu-toolchain. Everything is downloaded into
# a cache directory next to this script.
#
# What it provides:
#
#	clang, as, ar, nm, strip, ranlib   LLVM (Debian packages)
#	ld64.lld                           LLVM (Debian package)
#	mig, migcom                        Apple's Mach Interface Generator,
#	                                   cross platform port
#	tcsh                               the shell doconf needs
#	xcrun                              the shim the build system calls
#
# Note: LLVM's ld64.lld cannot link 32 bit ARM Mach-O images, so the
# final kernel link still needs Apple's ld64 (see README.md).

set -e

PREFIX=${1:-/tmp/xnu-toolchain}
HERE=$(cd "$(dirname "$0")" && pwd)
# The downloads are kept outside the tree: they are large and they are
# not part of the source.
CACHE=${XNU_TOOLCHAIN_CACHE:-/tmp/xnu-toolchain-cache}
LLVM_VER=${LLVM_VER:-19}
MIG_REPO=https://github.com/markmentovai/bootstrap_cmds
TCSH_PKG=tcsh

mkdir -p "$PREFIX/bin" "$CACHE"

echo "== packages =="
cd "$CACHE"
PKGS="clang-$LLVM_VER lld-$LLVM_VER llvm-$LLVM_VER libllvm$LLVM_VER libclang-cpp$LLVM_VER libclang-common-$LLVM_VER-dev $TCSH_PKG"
for p in $PKGS; do
	if [ ! -f "$p"_*.deb ]; then
		apt-get download "$p" >/dev/null 2>&1 || \
			echo "   could not download $p" >&2
	fi
done
for d in ./*.deb; do
	[ -f "$d" ] || continue
	dpkg-deb -x "$d" "$PREFIX/root"
done

LLVM_BIN="$PREFIX/root/usr/lib/llvm-$LLVM_VER/bin"
if [ ! -x "$LLVM_BIN/clang" ]; then
	echo "clang was not unpacked into $LLVM_BIN" >&2
	exit 1
fi
TCSH_BIN=$(ls "$PREFIX"/root/usr/bin/tcsh 2>/dev/null || true)

echo "== mig =="
if [ ! -x "$PREFIX/mig/migcom.tproj/migcom" ]; then
	cd "$CACHE"
	if [ ! -d bootstrap_cmds ]; then
		git clone --depth 1 "$MIG_REPO" bootstrap_cmds
	fi
	cd bootstrap_cmds
	autoreconf --install
	./configure
	make
	cp -a . "$PREFIX/mig"
fi

echo "== wrappers =="
cat > "$PREFIX/bin/xcrun" <<EOF
#!/bin/sh
# Minimal xcrun: the build system only uses "-find" and "--show-sdk-path".
tool=""
while [ \$# -gt 0 ]; do
	case "\$1" in
	-find) tool="\$2"; shift 2;;
	--show-sdk-path) echo "$PREFIX/sdk"; exit 0;;
	-sdk) shift 2;;
	-verbose|-log) shift;;
	*) shift;;
	esac
done
[ -n "\$tool" ] || exit 1
# The host tools are built with the same compiler, so that the compiler
# drives its own assembler.
if [ "\$tool" = "cc" ] || [ "\$tool" = "c++" ]; then
	echo "$PREFIX/bin/clang"
elif [ -x "$PREFIX/bin/\$tool" ]; then
	echo "$PREFIX/bin/\$tool"
else
	# tools this toolchain does not provide (bison, flex, ...) come from
	# the system
	command -v "\$tool" || exit 1
fi
EOF

cat > "$PREFIX/bin/clang" <<EOF
#!/bin/sh
# clang with the Apple "-arch" spelling: translate it into a Darwin target.
# The argument list is rebuilt with a rotation so that the quoting of the
# arguments survives.
count=\$#
while [ \$count -gt 0 ]; do
	arg=\$1
	shift
	case "\$arg" in
	-arch)
		arch=\$1
		shift
		count=\$((count - 1))
		set -- "\$@" "-target" "\$arch-apple-macos11"
		;;
	-isysroot)
		root=\$1
		shift
		count=\$((count - 1))
		# "-isysroot /" would hide the compiler's own headers
		if [ "\$root" != "/" ]; then
			set -- "\$@" "-isysroot" "\$root"
		fi
		;;
	*)
		set -- "\$@" "\$arg"
		;;
	esac
	count=\$((count - 1))
done
exec "$LLVM_BIN/clang" "\$@"
EOF

# A stand-in for Apple's libtool. The kernel build only uses it to make
# static archives, which llvm-ar does.
cat > "$PREFIX/bin/libtool" <<'EOF'
#!/bin/sh
out=""
objs=""
while [ $# -gt 0 ]; do
	case "$1" in
	-o) out="$2"; shift 2;;
	-static|-c|-no_warning_for_no_symbols) shift;;
	-*) shift;;
	*) objs="$objs $1"; shift;;
	esac
done
[ -n "$out" ] || exit 1
exec "@LLVM_AR@" crs "$out" $objs
EOF
sed -i "s|@LLVM_AR@|$LLVM_BIN/llvm-ar|" "$PREFIX/bin/libtool"

# The C++ driver: clang++ is clang with the C++ frontend. It needs the
# same "-arch" translation as the C compiler.
cat > "$PREFIX/bin/clang++" <<EOF
#!/bin/sh
# The Apple "-arch" spelling, translated into a Darwin target.
count=\$#
while [ \$count -gt 0 ]; do
	arg=\$1
	shift
	case "\$arg" in
	-arch)
		arch=\$1
		shift
		count=\$((count - 1))
		set -- "\$@" "-target" "\$arch-apple-macos11"
		;;
	-isysroot)
		root=\$1
		shift
		count=\$((count - 1))
		if [ "\$root" != "/" ]; then
			set -- "\$@" "-isysroot" "\$root"
		fi
		;;
	*)
		set -- "\$@" "\$arg"
		;;
	esac
	count=\$((count - 1))
done
exec "$LLVM_BIN/clang++" "\$@"
EOF

# The assembler: clang drives the integrated assembler and understands the
# Apple flags ("-arch", "-Q") that the build system uses. It needs the same
# "-arch" translation as the compiler, so it uses the same wrapper body.
cat > "$PREFIX/bin/as" <<EOF
#!/bin/sh
# The Apple "-arch" spelling, translated into a Darwin target.
count=\$#
while [ \$count -gt 0 ]; do
	arg=\$1
	shift
	case "\$arg" in
	-arch)
		arch=\$1
		shift
		count=\$((count - 1))
		set -- "\$@" "-target" "\$arch-apple-macos11"
		;;
	-isysroot)
		root=\$1
		shift
		count=\$((count - 1))
		if [ "\$root" != "/" ]; then
			set -- "\$@" "-isysroot" "\$root"
		fi
		;;
	--gdwarf-*)
		# the GNU assembler spelling of the debug format
		set -- "\$@" "-gdwarf-\${arg#--gdwarf-}"
		;;
	--*)
		# other GNU assembler options do not apply here
		;;
	*)
		set -- "\$@" "\$arg"
		;;
	esac
	count=\$((count - 1))
done
exec "$LLVM_BIN/clang" "\$@"
EOF

# The strip and the otool have to understand Mach-O, so the ones from the
# cctools build are used when they are available.
CCTOOLS_PREFIX=${CCTOOLS_PREFIX:-}
for tool in ar nm strip ranlib otool; do
	if [ -n "$CCTOOLS_PREFIX" ] && [ -x "$CCTOOLS_PREFIX/bin/$tool" ]; then
		cat > "$PREFIX/bin/$tool" <<EOF
#!/bin/sh
exec "$CCTOOLS_PREFIX/bin/$tool" "\$@"
EOF
	else
		cat > "$PREFIX/bin/$tool" <<EOF
#!/bin/sh
exec "$LLVM_BIN/llvm-$tool" "\$@"
EOF
	fi
done

# The Mach-O linker is provided under the name ld64 so that it does not
# shadow the system linker: the host tools are ordinary ELF programs.
cat > "$PREFIX/bin/ld64" <<EOF
#!/bin/sh
# LLVM's Mach-O linker. It cannot link 32 bit ARM Mach-O images, so it is
# only useful for arm64 and x86_64 targets.
exec "$LLVM_BIN/ld64.lld" -platform_version macos 11.0 11.0 "\$@"
EOF

cat > "$PREFIX/bin/mig" <<EOF
#!/bin/sh
export MIGCC=${MIGCC:-$LLVM_BIN/clang}
exec "$PREFIX/mig/migcom.tproj/mig.sh" "\$@"
EOF
cp "$PREFIX/mig/migcom.tproj/migcom" "$PREFIX/bin/migcom"
chmod +x "$PREFIX"/bin/*

if [ -n "$TCSH_BIN" ]; then
	cp "$TCSH_BIN" "$PREFIX/bin/tcsh"
	chmod +x "$PREFIX/bin/tcsh"
fi

mkdir -p "$PREFIX/sdk"

echo
echo "toolchain in $PREFIX"
echo "add it to the path with: export PATH=$PREFIX/bin:\$PATH"
