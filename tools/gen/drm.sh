#!/bin/sh
# drm.sh CC 'PROBE_FLAGS' - "make drm"'s probe for libdrm and for the rendering path (the Makefile's drm target says
# what the two paths are). Run from the project root with the compiler and the flags the REQUIRE probe links with
# (the system's include and library directories). It prints shell assignments on stdout for the recipe to eval -
#
#	hflags='-DSC_DRM -I/usr/include/libdrm ...'    the front end's compile flags
#	dpobj='src/platform_drm.o ...'                 its objects
#	gl_libs='-ldrm -lgbm -lEGL -lGL'               its link libraries
#	mode=drm-gbm                                   its build/.mode stamp: drm-gbm or drm-soft
#
# - and nothing else; messages go to stderr, and a system that cannot build the front end (no libdrm, or DRM_GL=gbm
# without GBM and EGL) stops the build here, saying what to install. DRM_GL in the environment chooses the path:
# soft, gbm (or hardware), or empty to probe and prefer GBM + EGL.
#
# Each library is probed the way the REQUIRE fragment probes the required ones: a real compile and link of a call
# it makes, with pkg-config's (or pkgconf's) flags when it knows the library. It is a file and not a fragment of the
# drm recipe for the reason tools/gen/frontend.sh and forge.sh are: the recipe is handed to the shell as one string,
# and the make bundled with the Windows toolchain truncates that string at 8 kB (see the note above MODE in the
# Makefile) - which "make drm" went past, so that on Windows it failed with the shell's "unexpected end of file"
# instead of saying that the DRM front end is for Linux and OpenBSD.
cc=$1
pflags=$2

mkdir -p build
try_lib() { # header body cflags libs: compiles and links?
	printf '#include <%s>\nint main(void){%s}\n' "$1" "$2" > build/.drmprobe.c
	# shellcheck disable=SC2086
	$cc $pflags $3 build/.drmprobe.c -o build/.drmprobe $4 >/dev/null 2>&1
}
done_() { rm -f build/.drmprobe.c build/.drmprobe build/.drmprobe.exe; }
q() { printf '%s\n' "$1" | sed "s/'/'\\\\''/g; 1s/^/'/; \$s/\$/'/"; }

pc=
for c in pkg-config pkgconf; do
	if command -v $c >/dev/null 2>&1; then pc=$c; break; fi
done

drm_cflags=; drm_libs=-ldrm
if [ -n "$pc" ] && $pc --exists libdrm 2>/dev/null; then
	drm_cflags=`$pc --cflags libdrm 2>/dev/null`; drm_libs=`$pc --libs libdrm 2>/dev/null`
fi
if try_lib xf86drmMode.h 'drmModeFreeResources(drmModeGetResources(0)); return drmAvailable();' \
     "$drm_cflags" "$drm_libs"; then
	echo "make: libdrm:$drm_libs" >&2
else
	echo "make: cannot compile and link <xf86drmMode.h> - the DRM front end needs libdrm and has no" >&2
	echo "  fallback. To get it:" >&2
	echo "    Debian / Ubuntu    apt install libdrm-dev" >&2
	echo "    OpenBSD            it is in xenocara, in base" >&2
	echo "  Or say where it is: make drm LIBFLAGS=... PLATFORM_LIBS='-ldrm ...'" >&2
	done_
	exit 1
fi

gl_mode=$DRM_GL; gbm_cflags=; gbm_libs='-lgbm -lEGL -lGL'
if [ -n "$pc" ] && $pc --exists gbm egl 2>/dev/null; then
	gbm_cflags=`$pc --cflags gbm egl 2>/dev/null`; gbm_libs="`$pc --libs gbm egl 2>/dev/null` -lGL"
fi
case "$gl_mode" in
soft)
	echo "make: DRM_GL=soft: the software path, gl_soft.c on dumb buffers" >&2 ;;
gbm|hardware|'')
	if try_lib gbm.h 'return gbm_create_device(0) == 0;' "$gbm_cflags" "$gbm_libs" &&
	   try_lib EGL/egl.h 'return eglInitialize(0, 0, 0) == 0;' "$gbm_cflags" "$gbm_libs"; then
		gl_mode=gbm; echo "make: GBM + EGL:$gbm_libs" >&2
	elif [ "$DRM_GL" = gbm ] || [ "$DRM_GL" = hardware ]; then
		echo "make: DRM_GL=$DRM_GL was asked for but GBM and EGL could not be compiled and linked." >&2
		echo "  Install them (apt install libgbm-dev libegl-dev libgl-dev; OpenBSD: they are in base)," >&2
		echo "  or build the software path with DRM_GL=soft make drm." >&2
		done_
		exit 1
	else
		gl_mode=soft
		echo "make: no usable GBM + EGL; building the software path (gl_soft.c on DRM dumb buffers)." >&2
		echo "      Install libgbm-dev, libegl-dev and libgl-dev for the hardware one." >&2
	fi ;;
*)
	echo "make: DRM_GL=$gl_mode is not one of soft, gbm" >&2
	done_
	exit 1 ;;
esac
done_

if [ "$gl_mode" = gbm ]; then
	hflags="-DSC_DRM $drm_cflags $gbm_cflags"
	dpobj='src/platform_drm.o src/drm_input_evdev.o src/drm_input_wscons.o'
	gl_libs="$drm_libs $gbm_libs"; mode=drm-gbm
else
	hflags="-Isrc/soft -DSC_SOFTGL -DSC_DRM -DSC_DRM_SOFT $drm_cflags"
	dpobj='src/platform_drm.o src/drm_input_evdev.o src/drm_input_wscons.o src/gl_soft.o'
	gl_libs="$drm_libs"; mode=drm-soft
fi
for v in hflags dpobj gl_libs mode; do
	eval "val=\$$v"
	printf '%s=%s\n' "$v" "$(q "$val")"
done
