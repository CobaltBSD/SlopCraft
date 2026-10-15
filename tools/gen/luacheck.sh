#!/bin/sh
# luacheck.sh CC_AND_FLAGS LINK_FLAGS - after the Makefile's REQUIRE has found a LuaJIT that compiles and links,
# check on OpenBSD that it also RUNS, and print what the client's link line needs for that:
#
#   (nothing)          it runs as it is - and on every system other than OpenBSD, where nothing is checked
#   -Wl,-z,nobtcfi     it runs only with branch-target CFI off for the process
#   nolua              it does not run at all: build without the Lua modding API
#
# OpenBSD enforces BTCFI (IBT on amd64, BTI on arm64) for every process, and a LuaJIT built without landing pads
# (before lang/luajit gained -DLUAJIT_ENABLE_CET_BR in 2025-10/11, or one built by hand without it) dies with
# SIGILL on its first indirect branch - inside luaL_newstate - so every Lua mod fails with "the Lua runtime could
# not be created". The program below does what src/mod_lua.c does first: create a state and run a loop hot enough
# to be compiled by the JIT and run as a trace. When that dies, the same program linked with -z nobtcfi
# (PT_OPENBSD_NOBTCFI) is tried, and if that one runs, that is the answer. See the BTCFI section of
# docs/manual/ch/02-building.tex: updating LuaJIT ("pkg_add -u luajit") makes this unnecessary, and is better.
#
# Messages go to stderr; stdout carries only the answer.
cc=$1
libs=$2
[ "`uname -s 2>/dev/null`" = OpenBSD ] || exit 0

src=build/.luacheck.c
bin=build/.luacheck
cat > "$src" << 'EOF'
#include <lua.h>
#include <lauxlib.h>
int main(void) {
	lua_State *L = luaL_newstate();
	if (!L) return 2;
	if (luaL_loadstring(L, "local x = 0 for i = 1, 1000 do x = x + i end return x") != 0) return 3;
	if (lua_pcall(L, 0, 1, 0) != 0) return 4;
	lua_close(L);
	return 0;
}
EOF

run() {        # run [extra link flags]: compile and run the program; prints its exit status, or "cc" when it would not build
	rm -f "$bin"
	$cc "$src" -o "$bin" $libs "$@" > /dev/null 2>&1 || { echo cc; return; }
	"./$bin" > /dev/null 2>&1
	echo $?
}

rc=`run`
answer=''
case $rc in
0|cc) ;;      # runs; or the check itself would not compile, which the link probe before it already vouched for
2)	echo "make: luaL_newstate() returns NULL with this LuaJIT, so it cannot run here - building without the Lua modding API" >&2
	answer=nolua ;;
3|4)	echo "make: this LuaJIT cannot run a trivial chunk (status $rc) - building without the Lua modding API" >&2
	answer=nolua ;;
*)	rc2=`run -Wl,-z,nobtcfi`
	if [ "$rc2" = 0 ]; then
		echo "make: this LuaJIT has no BTCFI landing pads (it died with status $rc); linking with -z nobtcfi so Lua mods" >&2
		echo "make:   work - that turns branch-target CFI off for the whole client. \"pkg_add -u luajit\" and a rebuild avoid it." >&2
		answer=-Wl,-z,nobtcfi
	else
		echo "make: this LuaJIT dies when run (status $rc, and $rc2 with -z nobtcfi) - building without the Lua modding API" >&2
		answer=nolua
	fi ;;
esac
rm -f "$src" "$bin" .luacheck.core      # OpenBSD writes a dying program's core to ./<name>.core
[ -z "$answer" ] || echo "$answer"
exit 0
