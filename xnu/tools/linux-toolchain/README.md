# Building this XNU tree on Linux

The kernel build system expects the Apple tools. This directory sets up a
Linux toolchain that builds the whole tree, including the final Mach-O
link of the 32 bit ARM kernel.

    sh build-linux-toolchain.sh /tmp/xnu-toolchain

The script downloads the pieces, builds Apple's ld64 from the cctools port
and writes the wrappers. It needs `git`, `cmake`, `ninja`, a C++20 compiler
and the `apt-get download` of the distribution.

Afterwards the tree is built with:

    export PATH=/tmp/xnu-toolchain/bin:$PATH
    export XCRUN=/tmp/xnu-toolchain/bin/xcrun
    export LD_LIBRARY_PATH=/tmp/xnu-toolchain/lib
    cd ../../..            # the xnu directory
    make TARGET_CONFIGS="debug arm MSM8226_DEMPSEY" \
        OBJROOT=/tmp/xnu-build/obj \
        PRIVSTUB_SCRIPT=$PWD/tools/linux-toolchain/mkprivstub.sh \
        PRIVSTUB_OBJ=/tmp/xnu-build/obj/DEBUG_ARM_MSM8226_DEMPSEY/privstub.o \
        NM=/tmp/xnu-toolchain/root/usr/lib/llvm-19/bin/llvm-nm

The result is `mach_kernel.sys` (with the symbols) and `mach_kernel`
(stripped) in `OBJROOT/DEBUG_ARM_MSM8226_DEMPSEY`.

## What the toolchain provides

| tool | source |
| --- | --- |
| clang, clang++ | LLVM 19 (Debian packages) |
| as | clang with the integrated assembler |
| ar, nm, ranlib | LLVM 19 |
| strip, otool | the cctools build, they understand Mach-O |
| ld | a dispatcher: Apple's ld64 for the Mach-O targets, the system linker for the host tools |
| ld64 | Apple's linker, from the cctools port |
| libtool | a small stand-in that makes static archives |
| mig | Apple's Mach Interface Generator, cross platform port |
| tcsh | Debian package, the shell `doconf` needs |
| xcrun | a shim that answers "-find" and "--show-sdk-path" |

The wrappers translate the Apple spelling of the flags: "-arch armv7"
becomes "-target armv7-apple-macos11", and "-isysroot /" is dropped
because it would hide the compiler's own headers.

## The linker

The kernel is a 32 bit ARM Mach-O image. LLVM's Mach-O linker only handles
arm64 and x86_64:

    $ ld64 -arch armv7 -platform_version macos 11.0 11.0 ...
    ld64.lld: error: missing or unsupported -arch armv7

So Apple's ld64 is needed. It comes from the cctools port:

    <https://github.com/tpoechtrager/cctools-port>

That build has three dependencies on a distribution that does not package
them:

* Apple's TAPI library, from <https://github.com/tpoechtrager/apple-libtapi>.
  The script builds and installs it into the prefix.
* A `libdispatch`. ld64 uses dispatch only in the bitcode paths and in the
  ordering pass, so the script provides a serial implementation of
  `dispatch_once`, `dispatch_apply`, the queue and the group calls. The
  header goes to `$PREFIX/root/usr/include/dispatch/dispatch.h`.
* `libBlocksRuntime`, which the distribution does package.

The cctools installation provides a `strip` and an `otool` that understand
Mach-O, and its `ld`, which is the real ld64 with a wrapper around it.
The `ld` in the prefix is a dispatcher: the driver passes "-arch" for a
Mach-O target and the GNU flags for a host target, and the dispatcher
sends the first to ld64 and the second to the system linker. The host
tools are built with the same compiler as the kernel, so that the
compiler drives its own assembler.

The cctools installation also overwrites the wrappers that
`setup.sh` writes. `setup.sh` is therefore run after the cctools
installation, and the `strip` and the `otool` are taken from the cctools
tree afterwards.

## The private symbols

In the C++ ABI the library functions are replaceable, so a compiler emits
private references to them instead of ordinary ones. Those references are
satisfied by the C++ runtime archive that an Apple installation provides
(`libcc_kext.a`). This tree does not have that archive, so three
references (`_memcpy.2`, `_memcpy.413`, `_memset.188`) are left undefined
and the link fails.

`mkprivstub.sh` reads the list of objects that go into the kernel, finds
the undefined private symbols and writes an assembly stub that defines
each of them and binds it to the ordinary function of the same name. The
link rule runs it before the link:

    make ... PRIVSTUB_SCRIPT=$PWD/tools/linux-toolchain/mkprivstub.sh \
             PRIVSTUB_OBJ=$OBJROOT/DEBUG_ARM_MSM8226_DEMPSEY/privstub.o

Both variables are empty by default, so a build on a Mac is unaffected.

## Changes the build needed

The tree is from 2013 and the current compiler is much stricter. The
following changes make it build again; they are all mechanical and do not
change what the code does.

* `makedefs/MakeInc.def`: the C dialect is now stated explicitly
  (`-std=gnu99`), the C++ dialect is stated separately
  (`-std=gnu++98 -fno-builtin`), the integer/pointer conversion
  diagnostics are not errors, and the C++ files do not use the stack
  protector, because a static initialiser of a C++ global needs an
  absolute reference to the stack guard and the Mach-O linker has no
  relocation for that.
* `makedefs/MakeInc.cmd`: the Linux branch uses the host compiler for
  the host tools, takes `MIGCC` from the target compiler, and lets
  `XCRUN` be overridden.
* `makedefs/MakeInc.rule`: the link rule calls the private symbol
  generator when `PRIVSTUB_SCRIPT` is set.
* `osfmk/conf/Makefile.arm`, `libkern/conf/Makefile.arm`: the standalone
  assembler is gone, so the flag that asked for it is gone as well.
* `osfmk/arm/bcopyinout.s`: the user mode load and store variants and
  the double word load do not exist on ARMv7-A. They were replaced with
  the instructions that do.
* Every `.s` file: the old "ldmfd"/"stmfd" suffixes are the old
  spelling of "ldmdb"/"stmdb".
* `bsd/conf/Makefile.template`: the "sed" that extracts the assembler
  symbols needs its "#" escaped, because a current sed treats a "#" at
  the start of an address as a comment.
* `osfmk/Makefile`: "kdp" was listed twice in the exported header list.
* `libkern/libkern/version.h.template`: the publication notice at the top
  was a "#" line, which is a preprocessor directive and not a comment.
* `libkern/kxld/kxld_object.h`: a current compiler wants a comma
  between the attributes.
* `osfmk/vm/vm_pageout.c`: a function definition did not match its
  declaration.
* `libkern/c++/OSRuntimeSupport.c`: the C++ runtime of a current
  compiler registers the destructors of global objects with
  `__cxa_atexit`. The kernel never runs them, so a stub was added.
* `osfmk/ipc/mach_msg.c`: the GSS code still uses the name the message
  code had before the `ipc_kmsg` rename, so a compatibility function was
  added.
* `iokit/IOKit/storage/Makefile`: the directory was in the exported
  header list but had no Makefile.
* `SETUP/config/doconf`: the shebang needs a tcsh that is in the path.

## What still does not work

The `config` component builds a symbol set with `kextsymboltool`, which
is an Apple tool that is not part of the cctools port. That step fails
and the `allsymbols` file is not produced. The kernel itself is complete
and unaffected: the symbol set is only used for the kext exports.
