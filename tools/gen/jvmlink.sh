#!/bin/sh
# jvmlink.sh CC EXE - the link flags a client with the Forge layer needs on OpenBSD, for the JVM it runs inside its
# own process. Prints them on stdout (nothing on every other system); messages go to stderr.
#
#   -Wl,-z,wxneeded   HotSpot writes its compiled code into memory that is writable and executable at once, and
#                     OpenBSD's W^X refuses such a mapping to every process whose executable does not carry
#                     PT_OPENBSD_WXNEEDED: the JVM dies at start-up with "Could not reserve enough space for code
#                     cache", and takes the game with it (HotSpot exits the process). The ports' java binary is
#                     linked the same way.
#   -Wl,-z,nobtcfi    the code HotSpot generates has no landing pads, so on a CPU that enforces branch-target CFI
#                     (IBT on amd64, BTI on arm64) the first indirect call into it is a SIGILL - the reason the
#                     ports link java with PT_OPENBSD_NOBTCFI too.
#
# Each is printed only when this linker accepts it: an OpenBSD old enough not to know -z nobtcfi does not enforce
# BTCFI either. And the kernel runs a wxneeded executable only from a file system mounted wxallowed - outside one
# exec(2) fails with "W^X binary outside wxallowed mountpoint" - so the directory EXE goes into is checked, and a
# warning says what to do when it is not on one. /usr/local is mounted wxallowed by the installer; /home is not.
cc=$1
exe=$2
[ "`uname -s 2>/dev/null`" = OpenBSD ] || exit 0

src=build/.jvmlink.c
bin=build/.jvmlink
mkdir -p build
echo 'int main(void) { return 0; }' > "$src"
flags=
for f in -Wl,-z,wxneeded -Wl,-z,nobtcfi; do
	rm -f "$bin"
	if $cc "$src" -o "$bin" $f > /dev/null 2>&1; then
		flags="$flags $f"
	else
		echo "make forge: this linker does not take $f; leaving it out" >&2
	fi
done
rm -f "$src" "$bin"

case "$flags" in
*wxneeded*)
	dir=`dirname "$exe"`
	mkdir -p "$dir"
	mp=`df -P "$dir" 2>/dev/null | awk 'NR == 2 { print $NF }'`
	if [ -n "$mp" ] && ! mount | awk -v mp="$mp" '$3 == mp' | grep -q wxallowed; then
		{
			echo "make forge: $exe is linked wxneeded for the JVM, and $dir is on $mp, which is not mounted wxallowed:"
			echo "  OpenBSD will refuse to run it there (\"W^X binary outside wxallowed mountpoint\"). Either add"
			echo "  wxallowed to $mp's options in /etc/fstab and remount it, or keep the SlopCraft folder on a file"
			echo "  system that has it (/usr/local does by default). The build without the Forge layer (make) needs neither."
		} >&2
	fi
	;;
esac
echo $flags
