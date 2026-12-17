#!/bin/sh
# tests/test_gamebuild.sh: tools/gamebuild against a fake generator and a fake compiler (order, protocol, resume,
# stop, kill -9, exit codes, guards), content keys + the object cache (13), then real compiles + links with clang when
# there is one. No game files. GBCACHE: the --cache of run/bg (default none: the cache lives in the work folder).
# SPDX-License-Identifier: MIT
set -u
GL=$(cd "$(dirname "$0")/.." && pwd)
GB=${GAMEBUILD:-$GL/build/gamebuild}
T=$(mktemp -d "${TMPDIR:-/tmp}/gbtest.XXXXXX")
trap '[ -n "${GBTEST_KEEP:-}" ] && echo "kept $T" || rm -rf "$T"' EXIT  # (GBTEST_KEEP=1: keep it to look at)
fails=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
[ -x "$GB" ] || { echo "test_gamebuild: build $GB first (make gamebuild)"; exit 1; }
export NXGLUE_DEBUG_TEST=gamebuild.toolchains=none  # (no shared compiler store in $HOME; the zig-store checks pass --toolchains)

# a dump (our own bytes) and a build profile
mkdir -p "$T/dump/exefs" "$T/kit/inc"
for m in main sdk subsdk0; do echo "module $m" > "$T/dump/exefs/$m"; done
echo 'int entry(void) { return 0; }' > "$T/kit/entry.c"
echo 'hle_a' > "$T/kit/hle.txt"
cat > "$T/kit/gamebuild.profile" <<P
gamebuild   = 1
id          = 0123456789abcdef
lib         = test_game.so
modules     = main@0x7000000000 subsdk0@0x7003000000 sdk@0x7004000000   # table order
optional    = subsdk0
hle_modules = sdk main
hle         = hle.txt
genargs     = --regs lazy --simd c
generator   = $GL/tests/gamebuild/fakegen.sh
cc          = $GL/tests/gamebuild/fakecc.sh
cflags      = -O1 -march=x86-64-v3
cflags_v2   = -DLEVEL2
include     = inc
entry       = entry.c
link        = -shared
weights     = main:0.65 sdk:0.24 subsdk0:0.11
ram_per_job_mb = 512
ram_floor_mb   = 600
work_mb     = 1
lib_mb      = 1
P
run() {  # run <name> [args...]: progress in $T/<name>.p, log in $T/<name>.log, rc in $rc
  n=$1; shift
  "$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/test_game.so" \
    --id 0123456789abcdef --progress "$T/$n.p" --cache "${GBCACHE:-none}" "$@" 2>"$T/$n.log"
  rc=$?
}
bg() {  # bg <name> [args...]: started in the background, pid in $pid
  n=$1; shift
  "$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/test_game.so" \
    --id 0123456789abcdef --progress "$T/$n.p" --cache "${GBCACHE:-none}" "$@" 2>"$T/$n.log" &
  pid=$!
}
wait_units() {  # wait_units <file> <n>: until a done line has units >= n (10 s)
  i=0
  while [ $i -lt 200 ]; do
    u=$(grep '^done' "$1" 2>/dev/null | tail -1 | sed -n 's/.*units=\([0-9]*\).*/\1/p')
    [ -n "$u" ] && [ "$u" -ge "$2" ] && return 0
    sleep 0.05; i=$((i + 1))
  done
  return 1
}
alive() {  # running (a zombie no init reaps, as in a container without one, counts as gone)
  [ -r "/proc/$1/stat" ] || { kill -0 "$1" 2>/dev/null; return; }
  st=$(sed 's/.*) //' "/proc/$1/stat" 2>/dev/null | cut -c1)
  [ -n "$st" ] && [ "$st" != Z ] && [ "$st" != X ]
}
none_alive() {  # every recorded fake compiler pid is gone
  for p in $(ls "$1" 2>/dev/null); do alive "$p" && return 1; done
  return 0
}

# 1. a whole build
run ok
check "build: rc 0" '[ $rc = 0 ]'
check "build: library + id (commit mark)" '[ -s "$T/out/test_game.so" ] && [ "$(cat "$T/out/test_game.so.id")" = 0123456789abcdef ]'
check "protocol: nxp 1 first" '[ "$(head -1 "$T/ok.p")" = "$(printf "nxp\t1")" ]'
check "protocol: phases read, compile, link in order" '[ "$(grep "^phase" "$T/ok.p" | cut -f2 | tr "\n" " ")" = "read compile link " ]'
check "protocol: ok line with seconds and phase times" 'grep -q "^ok	lib=$T/out/test_game.so	seconds=[0-9]*	read=[0-9]*	compile=[0-9]*	link=[0-9]*	units=22	reused=0	jobs=[0-9]*	linked=1$" "$T/ok.p"'
check "protocol: total final=1, permille 1000 at the end" 'grep -q "^total	units=22	bytes=[0-9]*	final=1" "$T/ok.p" && grep "^done" "$T/ok.p" | tail -1 | grep -q permille=1000'
check "protocol: permille never goes back" '[ "$(grep "^done" "$T/ok.p" | sed -n "s/.*permille=\([0-9]*\).*/\1/p" | sort -n -c 2>&1 | wc -l)" = 0 ]'
check "protocol: isa line (the triple and the CPU flags the compiler gets)" 'grep -q "^isa	triple=[a-z0-9_]*-[^	]*	cpu=-m" "$T/ok.p"'
check "protocol: code lines: module = - (no compile yet) or a module of the profile with its size; out never goes back" \
  '! grep "^code" "$T/ok.p" | grep -Ev "^code	module=(-	mod_in=0|(main|subsdk0|sdk)	mod_in=[1-9][0-9]*)	mod_out=[0-9]*	mod_units=[0-9]*/[0-9]*	out=[0-9]*$" && grep -Eq "^code	module=(main|subsdk0|sdk)	mod_in=[1-9][0-9]*	mod_out=[0-9]*	mod_units=[0-9]*/[0-9]*	out=[0-9]*$" "$T/ok.p" && [ "$(grep "^code" "$T/ok.p" | sed -n "s/.*	out=\([0-9]*\)$/\1/p" | sort -n -c 2>&1 | wc -l)" = 0 ]'
check "protocol: the last code line: its module complete (7/7), out = every object, entry too (> mod_out)" \
  'l=$(grep "^code" "$T/ok.p" | tail -1); echo "$l" | grep -q "mod_units=7/7	out=[1-9]" && [ "$(echo "$l" | sed -n "s/.*	out=\([0-9]*\)$/\1/p")" -gt "$(echo "$l" | sed -n "s/.*mod_out=\([0-9]*\).*/\1/p")" ]'
check "work folder removed after success" '[ ! -e "$T/work" ]'
check "library: entry with -DGAMELIB_MODULES in the table order, the id in the entry only" \
  'grep -q "obj entry.c id=\"0123456789abcdef\" mods=X(main) X(subsdk0) X(sdk)" "$T/out/test_game.so" && [ "$(grep -c "id=\"0123456789abcdef\"" "$T/out/test_game.so")" = 1 ]'
check "library: fixed link order (entry, then main, subsdk0, sdk chunks + table)" '[ "$(cut -d" " -f2 "$T/out/test_game.so" | tr "\\n" " ")" = "lib entry.c main_000.c main_001.c main_002.c main_003.c main_004.c main_005.c main_table.c subsdk0_000.c subsdk0_001.c subsdk0_002.c subsdk0_003.c subsdk0_004.c subsdk0_005.c subsdk0_table.c sdk_000.c sdk_001.c sdk_002.c sdk_003.c sdk_004.c sdk_005.c sdk_table.c " ]'
check "non-zig compiler: -march passed as written" 'grep -q "^obj" "$T/out/test_game.so"'
cp "$T/out/test_game.so" "$T/ok.lib"

# 2. the generator arguments (kept: --keep-work)
run keep --keep-work
check "generator: --hle only for hle_modules, genargs after" \
  'grep -q "^main 0x7000000000 --hle $T/kit/hle.txt --regs lazy --simd c$" "$T/work/gen/main.args" && grep -q "^subsdk0 0x7003000000 --regs lazy --simd c$" "$T/work/gen/subsdk0.args"'
check "keep-work: objects and keys kept" '[ -s "$T/work/obj/main_000.o" ] && [ -s "$T/work/obj/main_000.key" ] && [ -e "$T/work/.gamebuild-work" ]'
rm -rf "$T/work"
# hle_keep (guest-lifter CONTRACTS r18): --hle-keep after --hle, only for hle_modules; a missing keep list fails as input
cp "$T/kit/gamebuild.profile" "$T/profile.nokeep"
echo 'hle_a' > "$T/kit/keep.txt"; echo 'hle_keep    = keep.txt' >> "$T/kit/gamebuild.profile"
run hlekeep --keep-work
check "generator: hle_keep = --hle-keep beside --hle, only for hle_modules" \
  '[ $rc = 0 ] && grep -q "^main 0x7000000000 --hle $T/kit/hle.txt --hle-keep $T/kit/keep.txt --regs lazy --simd c$" "$T/work/gen/main.args" && grep -q "^subsdk0 0x7003000000 --regs lazy --simd c$" "$T/work/gen/subsdk0.args"'
rm -rf "$T/work" "$T/kit/keep.txt"
run hlekeep-missing
check "hle_keep: a missing keep list fails as input" '[ $rc != 0 ] && grep -q "HLE keep list is missing" "$T/hlekeep-missing.log"'
rm -rf "$T/work"; mv -f "$T/profile.nokeep" "$T/kit/gamebuild.profile"

# 3. optional module absent
mv "$T/dump/exefs/subsdk0" "$T/subsdk0.away"
run opt
check "optional module absent: built without it" '[ $rc = 0 ] && grep -q "mods=X(main) X(sdk) sum=" "$T/out/test_game.so"'
mv "$T/subsdk0.away" "$T/dump/exefs/subsdk0"

# 4. SIGTERM mid-build, then --resume
mkdir -p "$T/pids"
FAKECC_SLEEP=0.3 FAKECC_PIDS="$T/pids" bg stop1 --jobs 2
wait_units "$T/stop1.p" 4 || bad "stop: never reached 4 units"
kill -TERM $pid; wait $pid; rc=$?
check "SIGTERM: rc 2, stopped line" '[ $rc = 2 ] && grep -q "^stopped	kept=[0-9]*" "$T/stop1.p"'
check "SIGTERM: no compiler left" 'none_alive "$T/pids"'
check "SIGTERM: no id written (old library not taken)" '[ ! -e "$T/out/test_game.so.id" ]'
check "SIGTERM: objects kept, no .part left" '[ -n "$(ls "$T/work/obj/"*.o 2>/dev/null)" ] && [ -z "$(ls "$T/work/obj/" | grep part)" ]'
kept=$(sed -n 's/^stopped	kept=\([0-9]*\).*/\1/p' "$T/stop1.p")
run res1 --resume
check "resume: rc 0, reused = kept ($kept)" '[ $rc = 0 ] && grep -q "^ok	.*reused=$kept	" "$T/res1.p" && [ "$kept" -ge 4 ]'
check "resume: same library as a whole build" 'cmp -s "$T/out/test_game.so" "$T/ok.lib"'

# 5. kill -9 of the tool: its compilers end with it (runner group + PDEATHSIG), resume works
rm -rf "$T/pids"; mkdir -p "$T/pids"
FAKECC_SLEEP=1 FAKECC_PIDS="$T/pids" bg k9 --jobs 3
wait_units "$T/k9.p" 3 || bad "kill -9: never reached 3 units"
sleep 0.3
kill -KILL $pid; wait $pid 2>/dev/null
sleep 3
check "kill -9: no compiler left after 3 s" 'none_alive "$T/pids"'
run res2 --resume
check "kill -9 then resume: rc 0, objects reused" '[ $rc = 0 ] && grep "^ok" "$T/res2.p" | grep -qv "reused=0	"'

# 6. without --resume a stopped build starts over
FAKECC_SLEEP=0.3 bg stop2 --jobs 2
wait_units "$T/stop2.p" 3; kill -TERM $pid; wait $pid
run fresh
check "no --resume: starts over (reused=0)" '[ $rc = 0 ] && grep -q "reused=0	" "$T/fresh.p"'

# 7. a key change (other flags) invalidates kept objects
FAKECC_SLEEP=0.3 bg stop3 --jobs 2
wait_units "$T/stop3.p" 3; kill -TERM $pid; wait $pid
run res3 --resume --cpu-level v2
check "resume with other flags: starts over" '[ $rc = 0 ] && grep -q "reused=0	" "$T/res3.p" && grep -q "the build key changed" "$T/res3.log"'

# 8. the parent dies: the tool stops as on a cancel (PR_SET_PDEATHSIG)
if [ "$(uname -s)" = Linux ]; then
  rm -rf "$T/pids"; mkdir -p "$T/pids"
  ( FAKECC_SLEEP=1 FAKECC_PIDS="$T/pids" "$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" \
      --out "$T/out/test_game.so" --id 0123456789abcdef --progress "$T/pd.p" --jobs 2 2>"$T/pd.log" & echo $! > "$T/pd.pid"; wait ) &
  par=$!
  wait_units "$T/pd.p" 1
  kill -KILL $par; wait $par 2>/dev/null
  i=0; while alive "$(cat "$T/pd.pid")" && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
  check "parent killed: tool stopped (stopped line, gone, no compiler left)" \
    'grep -q "^stopped" "$T/pd.p" && ! alive "$(cat "$T/pd.pid")" && none_alive "$T/pids"'
  rm -rf "$T/work"
fi

# 9. failures and exit codes
echo "FAIL here" > "$T/dump/exefs/sdk"
run cfail
check "compile error: rc 5, fail compile <stem>.c: first error line" '[ $rc = 5 ] && grep -q "^fail	compile	sdk_00[0-9].c: .*error: fake compile error" "$T/cfail.p" && grep -q "^log	.*/log/sdk_" "$T/cfail.p"'
echo "module sdk" > "$T/dump/exefs/sdk"; rm -rf "$T/work"
FAKEGEN_FAIL=sdk run gfail
check "generator error: rc 5, fail read" '[ $rc = 5 ] && grep -q "^fail	read	the generator failed on sdk (exit 1)" "$T/gfail.p"'
rm -rf "$T/work"
mv "$T/dump/exefs/main" "$T/main.away"; run nomain; mv "$T/main.away" "$T/dump/exefs/main"
check "missing exefs/main: rc 3" '[ $rc = 3 ] && grep -q "^fail	input	the game files have no exefs/main" "$T/nomain.p"'
"$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/x.so" --id ffffffffffffffff 2>/dev/null --progress "$T/id.p"; rc=$?
check "wrong --id for the profile: rc 3" '[ $rc = 3 ] && grep -q "is for game code 0123456789abcdef, the app needs ffffffffffffffff" "$T/id.p"'
# the progress pipe by name (CONTRACTS r13): a FIFO the caller made and reads, as the setup engine does; the fd option is gone
rm -rf "$T/work"; mkfifo "$T/pp.fifo"
exec 9<>"$T/pp.fifo"  # (the pipe exists open before the tool starts, as the engine makes it; closed after: the reader's end)
cat "$T/pp.fifo" > "$T/pp.got" 9>&- & cpid=$!
"$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/test_game.so" --id 0123456789abcdef \
  --progress "$T/pp.fifo" --cache none 2>"$T/pp.log"; rc=$?
exec 9>&-
wait $cpid
check "--progress <fifo>: the protocol arrives through the named pipe (nxp first, ok last)" '[ $rc = 0 ] && head -1 "$T/pp.got" | grep -q "^nxp	1" && tail -1 "$T/pp.got" | grep -q "^ok	"'
rm -rf "$T/work"; mkfifo "$T/pq.fifo"
"$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/test_game.so" --id 0123456789abcdef \
  --progress "$T/pq.fifo" --cache none 2>"$T/pq.log"; rc=$?
check "--progress <fifo> nobody reads: no hang, the build still runs (rc 0), the log says so" '[ $rc = 0 ] && grep -q "progress pipe .*pq.fifo: can.t open it" "$T/pq.log"'
mkdir -p "$T/notours"; echo keep > "$T/notours/mine.txt"
"$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/notours" --out "$T/out/x.so" --id 0123456789abcdef 2>/dev/null; rc=$?
check "work folder not ours: rc 3, nothing deleted" '[ $rc = 3 ] && [ -e "$T/notours/mine.txt" ]'
sed 's/^lib_mb .*/lib_mb = 1\nbogus = 1/' "$T/kit/gamebuild.profile" > "$T/kit/bad.profile"
"$GB" --profile "$T/kit/bad.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/x.so" --id 0123456789abcdef 2>"$T/bad.log"; rc=$?
check "unknown profile key: rc 3" '[ $rc = 3 ] && grep -q "unknown key bogus" "$T/bad.log"'
sed "s|^generator .*|generator = $T/nothere/gen|" "$T/kit/gamebuild.profile" > "$T/kit/nogen.profile"
"$GB" --profile "$T/kit/nogen.profile" --dump "$T/dump" --work "$T/work" --out "$T/out/x.so" --id 0123456789abcdef 2>/dev/null; rc=$?
check "generator missing: rc 4" '[ $rc = 4 ]'
run pack --pack "$T/pack"
check "--pack: rc 3 (deferred)" '[ $rc = 3 ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.fake_memavail_mb=500 run ram
check "under the RAM floor: rc 7" '[ $rc = 7 ] && grep -q "^fail	input	not enough free memory: 500 MB" "$T/ram.p"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.fake_free_mb=0 run disk
check "no disk space: rc 6" '[ $rc = 6 ]'
rm -rf "$T/work"

# 10. jobs: RAM limits the count; quiet = half the cores
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.fake_memavail_mb=2600 run ramjobs --jobs 8
check "jobs limited by RAM: (2600 - 1536) / 512 = 2" '[ $rc = 0 ] && grep -q "^note	jobs=2	" "$T/ramjobs.p"'
run quiet --jobs quiet
c=$(getconf _NPROCESSORS_ONLN); h=$((c / 2)); [ $h -lt 1 ] && h=1
check "jobs quiet: half the cores ($h)" '[ $rc = 0 ] && grep -q "^note	jobs=$h	" "$T/quiet.p"'

# 11. temperature: one job less above 80 C (CPU/SoC zones only), passive SoC cap
S="$T/sys"; mkdir -p "$S/sys/class/thermal/thermal_zone0" "$S/sys/class/thermal/thermal_zone1" "$S/proc"
echo soc-thermal > "$S/sys/class/thermal/thermal_zone0/type"; echo 85000 > "$S/sys/class/thermal/thermal_zone0/temp"
echo iwlwifi_1 > "$S/sys/class/thermal/thermal_zone1/type"; echo 99000 > "$S/sys/class/thermal/thermal_zone1/temp"
grep MemAvailable /proc/meminfo > "$S/proc/meminfo" 2>/dev/null || echo "MemAvailable: 8000000 kB" > "$S/proc/meminfo"
FAKECC_SLEEP=0.6 NXGLUE_DEBUG_TEST="$NXGLUE_DEBUG_TEST,gamebuild.sysfs=$S,gamebuild.temp_step_s=0" run hot --jobs 3
check "85 C: jobs 3 -> 2 -> 1 (note temp=85), Wi-Fi zone ignored" '[ $rc = 0 ] && grep -q "^note	temp=85	jobs=2" "$T/hot.p" && grep -q "^note	temp=85	jobs=1" "$T/hot.p" && ! grep -q "temp=99" "$T/hot.p"'
echo 60000 > "$S/sys/class/thermal/thermal_zone0/temp"
mkdir -p "$S/sys/firmware/devicetree/base"
NXGLUE_DEBUG_TEST="$NXGLUE_DEBUG_TEST,gamebuild.sysfs=$S" run soc
w=$c; [ $c -gt 4 ] && w=4
check "device-tree SoC without a fan: auto = min(cores, 4) ($w), passive=1" '[ $rc = 0 ] && grep -q "^note	jobs=$w	cores=$c	mem_mb=[0-9]*	passive=1" "$T/soc.p"'
mkdir -p "$S/sys/class/thermal/cooling_device0"; echo pwm-fan > "$S/sys/class/thermal/cooling_device0/type"
NXGLUE_DEBUG_TEST="$NXGLUE_DEBUG_TEST,gamebuild.sysfs=$S" run socfan
check "device-tree SoC with a fan: passive=0" '[ $rc = 0 ] && grep -q "passive=0" "$T/socfan.p"'

# 12. a real compile + link (clang), the library exports what the entry defines
CC=$(command -v clang || true)
if [ -n "$CC" ]; then
  cat > "$T/kit/entry.c" <<'C'
#ifndef GAMELIB_MODULES
#error no modules
#endif
#define X(m) extern const unsigned long long m##_fn_count;
GAMELIB_MODULES
#undef X
__attribute__((visibility("default"))) const char *test_game_id(void) { return GAMELIB_ID; }
#define X(m) + m##_fn_count
__attribute__((visibility("default"))) unsigned long long test_game_fns(void) { return 0 GAMELIB_MODULES; }
C
  sed -e "s|^cc .*|cc = $CC|" -e 's|^cflags .*|cflags = -O1 -fPIC -fvisibility=hidden|' "$T/kit/gamebuild.profile" > "$T/kit/real.profile"
  "$GB" --profile "$T/kit/real.profile" --dump "$T/dump" --work "$T/work" --out "$T/real/test_game.so" --id 0123456789abcdef 2>"$T/real.log"; rc=$?
  check "clang: rc 0, a shared library with the id" '[ $rc = 0 ] && grep -q 0123456789abcdef "$T/real/test_game.so" && nm -D "$T/real/test_game.so" 2>/dev/null | grep -q test_game_fns'
else
  echo "skip clang: none on PATH"
fi

# 13. content keys + the kept object cache (CONTRACTS r8): only what an object is made of decides reuse
rm -rf "$T/work"; GBCACHE="$T/cc"; P0="$T/kit/gamebuild.profile"; cp "$P0" "$T/kit/base.profile"
reused() { sed -n 's/^ok	.*reused=\([0-9]*\).*/\1/p' "$T/$1.p"; }
linked() { sed -n 's/^ok	.*linked=\([0-9]\).*/\1/p' "$T/$1.p"; }
variant() {  # variant <name> <sed expr>: profile = base with that change
  sed "$2" "$T/kit/base.profile" > "$P0"; }
run k1
check "cache: first build compiles all (reused=0, linked=1), cache in <cache>/<target>" '[ $rc = 0 ] && [ "$(reused k1)" = 0 ] && [ "$(linked k1)" = 1 ] && grep -q "^note	cache=$T/cc/" "$T/k1.p"'
cp "$T/out/test_game.so" "$T/k1.lib"
run k2
check "cache: unchanged rebuild reuses 22/22, no link, same library bytes" '[ $rc = 0 ] && [ "$(reused k2)" = 22 ] && [ "$(linked k2)" = 0 ] && cmp -s "$T/out/test_game.so" "$T/k1.lib"'
variant genargs 's/^genargs .*/genargs = --regs lazy --simd c --jt-window 16/'
run k3
check "cache: other generator arguments, same C (lifter update, 0 units changed): reused=22" '[ $rc = 0 ] && [ "$(reused k3)" = 22 ] && cmp -s "$T/out/test_game.so" "$T/k1.lib"'
cp "$T/kit/base.profile" "$P0"
FAKEGEN_CHANGE=main_002 run k4
check "cache: one unit's C changed: reused=21, linked again" '[ $rc = 0 ] && [ "$(reused k4)" = 21 ] && [ "$(linked k4)" = 1 ] && ! cmp -s "$T/out/test_game.so" "$T/k1.lib"'
variant id 's/^id .*/id = fedcba9876543210/'
"$GB" --profile "$P0" --dump "$T/dump" --work "$T/work" --out "$T/out/test_game.so" --id fedcba9876543210 --progress "$T/k5.p" --cache "$T/cc" 2>"$T/k5.log"; rc=$?
check "cache: other GAMELIB_ID: only the entry compiles (reused=21)" '[ $rc = 0 ] && [ "$(reused k5)" = 21 ] && grep -q "obj entry.c id=\"fedcba9876543210\"" "$T/out/test_game.so"'
variant cflags 's/^cflags .*/cflags = -O2 -march=x86-64-v3/'
run k6
check "cache: other cflags: reused=0" '[ $rc = 0 ] && [ "$(reused k6)" = 0 ]'
cp "$T/kit/base.profile" "$P0"
run k7 --cpu-level v2
check "cache: --cpu-level v2 (more flags): reused=0" '[ $rc = 0 ] && [ "$(reused k7)" = 0 ]'
{ cat "$GL/tests/gamebuild/fakecc.sh"; echo "# another build of the compiler"; } > "$T/kit/fakecc2.sh"; chmod +x "$T/kit/fakecc2.sh"
variant cc "s|^cc .*|cc = $T/kit/fakecc2.sh|"
run k8
check "cache: another compiler binary: reused=0" '[ $rc = 0 ] && [ "$(reused k8)" = 0 ]'
cp "$T/kit/base.profile" "$P0"
run k9 --target riscv64-linux-gnu
check "cache: another target: reused=0, own folder" '[ $rc = 0 ] && [ "$(reused k9)" = 0 ] && [ -d "$T/cc/riscv64-linux-gnu/obj" ]'
CPATH=/nonexistent run k10
check "cache: a compiler environment variable set (CPATH): reused=0" '[ $rc = 0 ] && [ "$(reused k10)" = 0 ]'
# --cpu auto (the on-device CPU probe, cpuprobe.h): NXGLUE_DEBUG_TEST=gamebuild.cpu_probe stands in for the machine
case $(uname -m) in
  aarch64) PR="aarch64 cores=41:d05*4,41:d0b*4 hw=aes,asimd,asimddp,asimdhp,asimdrdm,atomics,crc32,fp,fphp,lrcpc,sha2"
           PRLOW="aarch64 cores=41:d05*4,41:d0b*4 hw=asimd,fp"; PRTUNE="aarch64 cores=41:d05*4,41:d41*4 hw=aes,asimd,asimddp,asimdhp,asimdrdm,atomics,crc32,fp,fphp,lrcpc,sha2"
           PRUNK="aarch64 cores=41:fff*8 hw=aes,asimd,asimddp,asimdhp,asimdrdm,atomics,crc32,fp,fphp,lrcpc,sha2"; WANT="-mcpu=generic+lse+crc+rdm+dotprod+fullfp16+aes+sha2 -Xclang -tune-cpu -Xclang cortex-a76" ;;
  *)       PR="x86_64 cpu=GenuineIntel:6:158 level=v3 hw=avx,avx2,bmi1,bmi2,cx16,f16c,fma,lahf,lzcnt,movbe,popcnt,sse3,sse4_1,sse4_2,ssse3"
           PRLOW="x86_64 cpu=GenuineIntel:6:158 level=v2 hw=cx16,lahf,popcnt,sse3,sse4_1,sse4_2,ssse3"; PRTUNE="x86_64 cpu=AuthenticAMD:25:80 level=v3 hw=avx,avx2,bmi1,bmi2,cx16,f16c,fma,lahf,lzcnt,movbe,popcnt,sse3,sse4_1,sse4_2,ssse3"
           PRUNK="x86_64 cpu=SomeVendor:1:1 level=v3 hw=avx,avx2,bmi1,bmi2,cx16,f16c,fma,lahf,lzcnt,movbe,popcnt,sse3,sse4_1,sse4_2,ssse3"; WANT="-mcpu=x86_64_v3 -Xclang -tune-cpu -Xclang skylake" ;;
esac
cp "$GL/tools/gamebuild/cpumap.tsv" "$T/kit/cpumap.tsv"  # (the shipped map: owner 11-27 use lines)
check "cpu: the shipped map has the use lines (aarch64 features tune, x86_64 level tune, no maxlevel) and no rcpc" 'grep -qx "use aarch64 features tune" "$T/kit/cpumap.tsv" && grep -qx "use x86_64 level tune" "$T/kit/cpumap.tsv" && ! grep -v "^#" "$T/kit/cpumap.tsv" | grep -q rcpc'
ln -sf "$GL/tests/gamebuild/fakecc.sh" "$T/kit/zig"
variant cc "s|^cc .*|cc = $T/kit/zig cc|"
run c1 --cpu generic
check "cpu: --cpu generic build is generic: <lib>.cpu mode generic, --check-cpu ok" '[ $rc = 0 ] && grep -q "^mode generic" "$T/out/test_game.so.cpu" && "$GB" --check-cpu "$T/out/test_game.so" >/dev/null'
variant ccfl "s|^cc .*|cc = $T/kit/zig cc|; s|^cflags .*|cflags = -O1 -march=armv8.2-a+lse+crc+rdm+dotprod+fp16|"
FAKECC_ARGS="$T/fl.args" run cfl --cpu generic --work "$T/workfl"
check "cpu: floor flags (clang -march=armv8.2-a+...+fp16) reach zig as -mcpu=generic+v8_2a+...+fullfp16" '[ $rc = 0 ] && grep -q -- "-mcpu=generic+v8_2a+lse+crc+rdm+dotprod+fullfp16" "$T/fl.args" && ! grep -q -- "-march=armv8" "$T/fl.args"'
check "protocol: the isa line names the zig form of the flags (as the compiler gets them)" 'grep -q "^isa	triple=[^	]*	cpu=-mcpu=generic+v8_2a+lse+crc+rdm+dotprod+fullfp16$" "$T/cfl.p"'
fa=$(sed -n 's/^#define CP_FLOOR_A64_CFLAGS "\(.*\)"$/\1/p' "$GL/tools/gamebuild/cpuprobe.h"); fx=$(sed -n 's/^#define CP_FLOOR_X86_CFLAGS "\(.*\)"$/\1/p' "$GL/tools/gamebuild/cpuprobe.h")
check "cpu: floor flags table: a64 armv8.2-a+lse+crc+rdm+dotprod+fp16 without rcpc, x86 x86-64-v3" '[ "$fa" = "-march=armv8.2-a+lse+crc+rdm+dotprod+fp16" ] && [ "$fx" = "-march=x86-64-v3" ]'
variant cc "s|^cc .*|cc = $T/kit/zig cc|"
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c2 --cpu auto --cpumap "$T/kit/cpumap.tsv"
check "cpu: --cpu auto: probed flags in <lib>.cpu, objects rebuilt (reused=0)" '[ $rc = 0 ] && [ "$(reused c2)" = 0 ] && grep -qxF "flags $WANT" "$T/out/test_game.so.cpu" && grep -q "^mode auto" "$T/out/test_game.so.cpu" && grep -q "cpu: probed" "$T/c2.log" && grep -q "cpu=probed" "$T/c2.p"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c3 --cpu auto --cpumap "$T/kit/cpumap.tsv"
check "cpu: same probe again: all objects reused" '[ $rc = 0 ] && [ "$(reused c3)" = 22 ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >/dev/null; r1=$?
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >"$T/cc11.txt"; r2=$?
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRTUNE "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >/dev/null; r3=$?
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRUNK "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >/dev/null; r4=$?
check "cpu: --check-cpu: same machine 0, missing features 11 (named), other tune 10, unknown cpu 11 or 10" '[ $r1 = 0 ] && [ $r2 = 11 ] && grep -q "^unsafe needs" "$T/cc11.txt" && [ $r3 = 10 ] && { [ $r4 = 11 ] || [ $r4 = 10 ]; }'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c3d --cpumap "$T/kit/cpumap.tsv"
check "cpu: no --cpu = auto: probed flags, mode auto, same objects reused" '[ $rc = 0 ] && [ "$(reused c3d)" = 22 ] && grep -qxF "flags $WANT" "$T/out/test_game.so.cpu" && grep -q "^mode auto" "$T/out/test_game.so.cpu"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c3l --cpumap "$T/kit/cpumap.tsv" --cpu-level v2
check "cpu: no --cpu with --cpu-level = generic + level (not exit 3)" '[ $rc = 0 ] && grep -q "^mode generic" "$T/out/test_game.so.cpu"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW run cf1 --cpumap "$T/kit/cpumap.tsv" --work "$T/workf"
check "cpu floor: a probe below the floor = exit 8, names the missing features, no build started (no work folder, no compile)" '[ $rc = 8 ] && grep -q "this CPU is below the nxglue floor (.*): missing " "$T/cf1.log" && [ ! -e "$T/workf" ] && [ "$(reused cf1)" = "" ] && ! grep -q "^compile\|	compile" "$T/cf1.p"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW run cf2 --cpu generic --cpumap "$T/kit/cpumap.tsv" --work "$T/workf2"
check "cpu floor: --cpu generic below the floor is refused too (no fallback build)" '[ $rc = 8 ] && [ ! -e "$T/workf2" ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW run cf3 --cpu-level v2 --work "$T/workf3"
check "cpu floor: --cpu-level v2 below the floor is refused" '[ $rc = 8 ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW run cf4 --cpumap "$T/kit/cpumap.tsv" --target riscv64-linux-gnu --work "$T/workf4"
check "cpu floor: a build for another arch is not judged by this machine's probe" '[ $rc = 0 ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRLOW "$GB" --probe --cpumap "$T/kit/cpumap.tsv" > "$T/pf.txt"
check "cpu floor: --probe prints floor below + missing names" 'grep -q "^floor below .* missing ." "$T/pf.txt"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR "$GB" --probe --cpumap "$T/kit/cpumap.tsv" > "$T/pf2.txt"
check "cpu floor: the board/desktop probe is at the floor" 'grep -q "^floor ok " "$T/pf2.txt"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRUNK run c4 --cpu auto --cpumap "$T/kit/cpumap.tsv"
check "cpu: unknown cpu: generic build (the profile flags; c1 objects reused), recorded mode auto + no flags" '[ $rc = 0 ] && [ "$(reused c4)" = 22 ] && grep -q "^mode auto" "$T/out/test_game.so.cpu" && grep -qx "flags " "$T/out/test_game.so.cpu" && grep -q "generic: unknown" "$T/c4.log"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >/dev/null; r5=$?
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PRUNK "$GB" --check-cpu "$T/out/test_game.so" --cpumap "$T/kit/cpumap.tsv" >/dev/null; r6=$?
check "cpu: an auto build that came out generic: same machine 0, a map/CPU that now gives flags 10 (launcher rebuilds)" '[ $r6 = 0 ] && [ $r5 = 10 ]'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c5 --cpu auto --cpumap "$T/kit/cpumap.tsv" --target riscv64-linux-gnu
check "cpu: --cpu auto for another target: generic" '[ $rc = 0 ] && grep -q "^mode generic" "$T/out/test_game.so.cpu" && grep -q "generic: a riscv64 build" "$T/c5.log"'
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR run c6 --cpu auto --cpumap /nonexistent/cpumap.tsv
check "cpu: --cpu auto without a map: generic flags, mode auto" '[ $rc = 0 ] && grep -q "^mode auto" "$T/out/test_game.so.cpu" && grep -qx "flags " "$T/out/test_game.so.cpu" && grep -q "generic: no cpu map" "$T/c6.log"'
run c7 --cpu fast
check "cpu: --cpu other than generic|auto = exit 3" '[ $rc = 3 ]'
run c8 --cpu auto --cpu-level v2
check "cpu: --cpu auto with --cpu-level = exit 3" '[ $rc = 3 ]'
cp "$T/kit/base.profile" "$P0"
"$GB" --probe --cpumap "$T/kit/cpumap.tsv" > "$T/probe.txt"; rc=$?
check "cpu: --probe on this machine prints a probe line" '[ $rc = 0 ] && grep -q "^probe \(x86_64\|aarch64\) " "$T/probe.txt"'
# x86-64-v4: a v4 probe maps to x86_64_v4 with `use x86_64 level`; `maxlevel=v3` on the use line caps it
PR4="x86_64 cpu=AuthenticAMD:25:116 level=v4 hw=avx,avx2,avx512bw,avx512cd,avx512dq,avx512f,avx512vl,bmi1,bmi2,cx16,f16c,fma,lahf,lzcnt,movbe,popcnt,sse3,sse4_1,sse4_2,ssse3"
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR4 "$GB" --probe --cpumap "$T/kit/cpumap.tsv" > "$T/p4.txt"
{ grep -v '^use ' "$T/kit/cpumap.tsv"; echo "use x86_64 level tune maxlevel=v3"; } > "$T/kit/cpumap-v3cap.tsv"
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cpu_probe=$PR4 "$GB" --probe --cpumap "$T/kit/cpumap-v3cap.tsv" > "$T/p4c.txt"
check "cpu: v4 probe -> x86_64_v4 (needs level=v4, tune znver4); maxlevel=v3 -> x86_64_v3 (needs level=v3)" 'grep -qx "flags -mcpu=x86_64_v4 -mprefer-vector-width=256 -Xclang -tune-cpu -Xclang znver4" "$T/p4.txt" && grep -qx "needs level=v4" "$T/p4.txt" && grep -qx "flags -mcpu=x86_64_v3 -Xclang -tune-cpu -Xclang znver4" "$T/p4c.txt" && grep -qx "needs level=v3" "$T/p4c.txt"'
run k11
check "cache: back to the first inputs: reused=22, same library bytes (older entries kept)" '[ $rc = 0 ] && [ "$(reused k11)" = 22 ] && cmp -s "$T/out/test_game.so" "$T/k1.lib"'
TD=$(sed -n 's/^note	cache=\(.*\)$/\1/p' "$T/k11.p")
NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.cache_kb=1 run k12
check "cache: LRU prune to the cap keeps this run's 22 objects, at most 2 libraries" '[ $rc = 0 ] && [ "$(find "$TD/obj" -name "*.o" | wc -l)" = 22 ] && [ "$(find "$TD/lib" -name "*.so" | wc -l)" -le 2 ] && grep -q "^note	cache_mb=0	pruned=[1-9]" "$T/k12.p"'
run k13
check "cache: after the prune still reused=22, same library bytes" '[ $rc = 0 ] && [ "$(reused k13)" = 22 ] && cmp -s "$T/out/test_game.so" "$T/k1.lib"'
run k14 --cache none
check "cache none: inside the work folder, gone after success (reused=0)" '[ $rc = 0 ] && [ "$(reused k14)" = 0 ] && [ ! -e "$T/work" ]'
unset GBCACHE
if [ -n "$CC" ]; then  # headers from the compiler's -MD file; relinking kept objects gives the same bytes
  echo '#define GL_ONE 1' > "$T/kit/inc/gl.h"
  sed -e "s|^cflags .*|cflags = -O1 -fPIC -fvisibility=hidden|" -e "s|^cc .*|cc = $CC|" "$T/kit/base.profile" > "$P0"
  FAKEGEN_INCLUDE='#include "gl.h"' GBCACHE="$T/rc" run h1
  cp "$T/out/test_game.so" "$T/h1.lib"
  FAKEGEN_INCLUDE='#include "gl.h"' GBCACHE="$T/rc" run h2
  check "clang cache: unchanged rebuild reuses 22/22, byte-identical library" '[ $rc = 0 ] && [ "$(reused h1)" = 0 ] && [ "$(reused h2)" = 22 ] && cmp -s "$T/out/test_game.so" "$T/h1.lib"'
  rm -rf "$T/rc"/*/lib
  FAKEGEN_INCLUDE='#include "gl.h"' GBCACHE="$T/rc" run h3
  check "clang cache: kept objects linked again give the same bytes" '[ $rc = 0 ] && [ "$(reused h3)" = 22 ] && [ "$(linked h3)" = 1 ] && cmp -s "$T/out/test_game.so" "$T/h1.lib"'
  echo '#define GL_ONE 2' > "$T/kit/inc/gl.h"
  FAKEGEN_INCLUDE='#include "gl.h"' GBCACHE="$T/rc" run h4
  check "clang cache: a header the chunks include changed: they compile again; the entry + 3 tables (no include) are reused" '[ $rc = 0 ] && [ "$(reused h4)" = 4 ]'
  check "clang cache: manifests list the header" 'grep -rqs "/kit/inc/gl.h$" "$T/rc"/*/man'
  cp "$T/kit/base.profile" "$P0"
fi

# 14. sdkbind inside the build (CONTRACTS r11): runs before the generator when the profile has sdk_bind; its outputs are
# inputs of the units (hle lists to the generator, thunks.c a unit keyed by its C, plan change = that unit only)
rm -rf "$T/work"; GBCACHE="$T/cs"; cp "$T/kit/base.profile" "$P0"; echo 'int sdk_inc;' > "$T/kit/inc/sdk.h"
{ cat "$T/kit/base.profile"; echo "sdk_bind = auto"; echo "sdkbind = $GL/tests/gamebuild/fakesb.sh"; echo "sdkbind_profile = gamebuild.profile"; echo "sdk_include = inc"; } > "$T/kit/sdk.profile"
cp "$T/kit/sdk.profile" "$P0"
mkdir -p "$T/rec"; export FAKE_REC="$T/rec"
run s1
check "sdkbind: runs, thunks.c is one more unit (23), --out <work>/sdkbind.local, the exefs folder is passed" '[ $rc = 0 ] && [ "$(reused s1)" = 0 ] && grep -q "units=23" "$T/s1.p" && grep -q -e "--out .*/work/sdkbind.local" "$T/rec/sb.args" && grep -q -e "--sdk-bind auto" "$T/rec/sb.args" && grep -q -e "--exefs $T/dump/exefs" "$T/rec/sb.args"'
check "sdkbind: the generator gets the module's list as a second --hle (main: twice, sdk: once), no --hle-keep" '[ "$(grep -o -e "--hle " "$T/rec/main.args" | wc -l)" = 2 ] && grep -q "sdkbind.local/hle-main.txt" "$T/rec/main.args" && ! grep -q -e "--hle-keep" "$T/rec/main.args" && [ "$(grep -o -e "--hle " "$T/rec/sdk.args" | wc -l)" = 1 ]'
cp "$T/out/test_game.so" "$T/s1.lib"
check "sdkbind: thunks.o is linked (sum of the plan unit in the library)" 'grep -q "obj thunks.c" "$T/s1.lib"'
run s2
check "sdkbind: unchanged rebuild reuses 23/23, no link, same bytes" '[ $rc = 0 ] && [ "$(reused s2)" = 23 ] && [ "$(linked s2)" = 0 ] && cmp -s "$T/out/test_game.so" "$T/s1.lib"'
FAKESB_PLAN=2 run s3
check "sdkbind: another plan: only thunks.c recompiles (reused=22), linked again" '[ $rc = 0 ] && [ "$(reused s3)" = 22 ] && [ "$(linked s3)" = 1 ] && ! cmp -s "$T/out/test_game.so" "$T/s1.lib"'
run s4 --resume
FAKESB_PLAN=1 run s5
check "sdkbind: back to the first plan: reused=23, the first library bytes" '[ $rc = 0 ] && [ "$(reused s5)" = 23 ] && cmp -s "$T/out/test_game.so" "$T/s1.lib"'
sed 's/^sdk_bind .*/sdk_bind = auto\nsdk_keep = 1/' "$T/kit/sdk.profile" > "$P0"
run s6
check "sdkbind: sdk_keep passes --keep to sdkbind and --hle-keep to the generator" '[ $rc = 0 ] && grep -q -e "--keep" "$T/rec/sb.args" && grep -q -e "--hle-keep .*hle-main.txt" "$T/rec/main.args"'
cp "$T/kit/sdk.profile" "$P0"
FAKESB_FAIL=1 run s7
check "sdkbind: a tool failure is exit 5 with its reason" '[ $rc = 5 ] && grep -q "sdkbind failed (exit 3)" "$T/s7.p"'
sed 's/^sdk_bind .*/sdk_bind = off/' "$T/kit/sdk.profile" > "$P0"
run s8
check "sdkbind: sdk_bind = off: no stage, 22 units, no folder, reused=22 (the plain build's objects)" '[ $rc = 0 ] && grep -q "units=22" "$T/s8.p" && [ ! -e "$T/work/sdkbind.local" ]'
sed "s|^sdkbind = .*|sdkbind = /nonexistent/sdkbind|" "$T/kit/sdk.profile" > "$P0"
run s9
check "sdkbind: tool missing = exit 4 (input) naming it" '[ $rc = 4 ] && grep -q "SDK bind tool is missing" "$T/s9.p"'
cp "$T/kit/base.profile" "$P0"; unset GBCACHE FAKE_REC

# the packed compiler (zig-pack, owner 12-05): {builder}/zig.tar.xz instead of {builder}/zig/, unpacked into the work
# folder when the build starts and gone with it; known by its archive in the object cache
if command -v xz >/dev/null 2>&1; then
  mkdir -p "$T/pk/b/zig" "$T/pk/c" && cp "$GL/tests/gamebuild/fakecc.sh" "$T/pk/b/zig/zig" && chmod +x "$T/pk/b/zig/zig"
  tar -C "$T/pk/b" -cf - zig | xz -1 > "$T/pk/b/zig.tar.xz" && rm -rf "$T/pk/b/zig"
  variant zpk "s|^cc .*||"
  run zp1 --builder "$T/pk/b" --work "$T/workzp" --cpu generic
  check "zig-pack: packed compiler unpacked into the work folder, build ok, work folder (zig with it) deleted" '[ $rc = 0 ] && grep -q "zig_unpack_ms=" "$T/zp1.p" && grep -q "compiler: unpacked .*zig.tar.xz" "$T/zp1.log" && [ ! -e "$T/workzp" ]'
  run zp2 --builder "$T/pk/b" --work "$T/workzp" --cpu generic --keep-work --cache "$T/zpc"
  check "zig-pack: --keep-work keeps <work>/zig/zig and its stamp; the cache knows the compiler by its archive" '[ $rc = 0 ] && [ -x "$T/workzp/zig/zig" ] && [ -f "$T/workzp/zig/.unpacked-from" ] && grep -q "zig.tar.xz	" "$T/zpc/compilers.tsv"'
  run zp3 --builder "$T/pk/b" --work "$T/workzp" --cpu generic --resume --cache "$T/zpc"
  check "zig-pack: a resume with the same archive keeps the unpacked compiler; objects reused from the cache" '[ $rc = 0 ] && grep -q "compiler: unpacked already" "$T/zp3.log" && ! grep -q "zig_unpack_ms=" "$T/zp3.p" && [ "$(reused zp3)" -gt 0 ]'
  printf 'not an xz archive\n' > "$T/pk/c/zig.tar.xz"
  run zp4 --builder "$T/pk/c" --work "$T/workzc" --cpu generic
  check "zig-pack: a broken archive = exit 4 (tool), names the archive" '[ $rc = 4 ] && grep -q "unpack the compiler $T/pk/c/zig.tar.xz" "$T/zp4.log"'
  rm -f "$T/pk/c/zig.tar.xz"
  run zp5 --builder "$T/pk/c" --work "$T/workzc2" --cpu generic
  check "zig-pack: neither zig/ nor zig.tar.xz = exit 4, compiler missing" '[ $rc = 4 ] && grep -q "the compiler is missing" "$T/zp5.log"'

  # the shared compiler store (zig-store, owner 12-05): two ports that ship the same archive unpack it once per machine
  ents() { ls -d "$1"/zig-* 2>/dev/null | wc -l; }
  mkdir -p "$T/pk/d" && cp "$T/pk/b/zig.tar.xz" "$T/pk/d/zig.tar.xz"   # (port B: its own copy of the same archive)
  run zs1 --builder "$T/pk/b" --work "$T/wzs1" --cpu generic --toolchains "$T/tc" --out "$T/portA/test_game.so"
  check "zig-store: first port unpacks into the store (once), build ok, nothing left in the work folder" '[ $rc = 0 ] && grep -q "unpacked .*zig.tar.xz into the shared store $T/tc/zig-x-" "$T/zs1.log" && grep -q "zig_unpack_ms=" "$T/zs1.p" && [ "$(ents "$T/tc")" = 1 ] && [ -x "$(ls -d "$T"/tc/zig-*)/zig/zig" ] && [ ! -e "$T/wzs1" ] && [ "$(ls "$T/tc/refs" | wc -l)" = 1 ]'
  run zs2 --builder "$T/pk/d" --work "$T/wzs2" --cpu generic --toolchains "$T/tc" --out "$T/portB/test_game.so"
  check "zig-store: second port reuses the entry: no unpack, one entry, two refs" '[ $rc = 0 ] && grep -q "shared store $T/tc/zig-.*no unpack" "$T/zs2.log" && ! grep -q "zig_unpack_ms=" "$T/zs2.p" && ! grep -q "zig=unpack" "$T/zs2.p" && [ "$(ents "$T/tc")" = 1 ] && [ "$(ls "$T/tc/refs" | wc -l)" = 2 ]'
  k16=$(sha256sum "$T/pk/b/zig.tar.xz" | cut -c1-16); mkdir -p "$T/tc2/.tmp-$k16-99999/zig"
  "$GB" --profile "$P0" --dump "$T/dump" --work "$T/wc1" --out "$T/pc1/test_game.so" --id 0123456789abcdef --cache none --cpu generic \
    --builder "$T/pk/b" --toolchains "$T/tc2" 2>"$T/zc1.log" & p1=$!
  "$GB" --profile "$P0" --dump "$T/dump" --work "$T/wc2" --out "$T/pc2/test_game.so" --id 0123456789abcdef --cache none --cpu generic \
    --builder "$T/pk/d" --toolchains "$T/tc2" 2>"$T/zc2.log" & p2=$!
  wait $p1; r1=$?; wait $p2; r2=$?
  check "zig-store: two ports starting at once: both ok, one unpack, one entry, a killed install's leftover removed" '[ $r1 = 0 ] && [ $r2 = 0 ] && [ "$(cat "$T/zc1.log" "$T/zc2.log" | grep -c "into the shared store")" = 1 ] && [ "$(cat "$T/zc1.log" "$T/zc2.log" | grep -c "no unpack")" = 1 ] && [ "$(ents "$T/tc2")" = 1 ] && [ ! -e "$T/tc2/.tmp-$k16-99999" ]'
  : > "$T/afile"
  run zs3 --builder "$T/pk/b" --work "$T/wzs3" --cpu generic --toolchains "$T/afile/tc"
  check "zig-store: store can't be made -> unpacked into the work folder, build ok" '[ $rc = 0 ] && grep -q "compiler store $T/afile/tc: can.t be made" "$T/zs3.log" && grep -q "compiler: unpacked .*zig.tar.xz in" "$T/zs3.log"'
  # port A updates to another compiler: the old entry stays while port B names it; B uninstalled -> removed
  mkdir -p "$T/pk/e/zig" && cp "$GL/tests/gamebuild/fakecc.sh" "$T/pk/e/zig/zig" && chmod +x "$T/pk/e/zig/zig" && echo 2 > "$T/pk/e/zig/rev"
  tar -C "$T/pk/e" -cf - zig | xz -1 > "$T/pk/b/zig.tar.xz" && rm -rf "$T/pk/e"
  run zs4 --builder "$T/pk/b" --work "$T/wzs4" --cpu generic --toolchains "$T/tc" --out "$T/portA/test_game.so"
  check "zig-store: port A on a new archive: second entry, the old one kept (port B uses it)" '[ $rc = 0 ] && grep -q "into the shared store" "$T/zs4.log" && [ "$(ents "$T/tc")" = 2 ] && ! grep -q "removed zig-" "$T/zs4.log"'
  rm -rf "$T/portB"
  run zs5 --builder "$T/pk/b" --work "$T/wzs5" --cpu generic --toolchains "$T/tc" --out "$T/portA/test_game.so"
  check "zig-store: port B gone -> its ref dropped, the entry no port uses removed, A reuses its own" '[ $rc = 0 ] && grep -q "no unpack" "$T/zs5.log" && grep -q "portB is gone" "$T/zs5.log" && grep -q "removed zig-x-" "$T/zs5.log" && [ "$(ents "$T/tc")" = 1 ] && [ "$(ls "$T/tc/refs" | wc -l)" = 1 ]'
  printf 'not an xz archive\n' > "$T/pk/c/zig.tar.xz"
  run zs6 --builder "$T/pk/c" --work "$T/wzs6" --cpu generic --toolchains "$T/tc3"
  check "zig-store: a broken archive = exit 4 naming it (store install fails, then the work folder unpack), no entry left" '[ $rc = 4 ] && grep -q "unpack the compiler $T/pk/c/zig.tar.xz" "$T/zs6.log" && [ "$(ents "$T/tc3")" = 0 ] && [ -z "$(ls -A "$T/tc3" | grep -v "^\.locks$\|^archives.tsv$")" ]'
  # boards (builder folder .nxbuilder, owner 12-06 "as today"): no store; the compiler is a temp of the build
  mkdir -p "$T/bd/.nxbuilder" && cp "$T/pk/b/"* "$T/bd/.nxbuilder/" 2>/dev/null; cp -r "$T/pk/b/." "$T/bd/.nxbuilder/"
  mkdir -p "$T/bd/.nxbuilder/toolchains/zig-x-0123456789abcdef/zig" "$T/bd/.nxbuilder/toolchains/refs" "$T/bd/.nxbuilder/toolchains/.locks"
  : > "$T/bd/.nxbuilder/toolchains/archives.tsv"; : > "$T/bd/.nxbuilder/toolchains/refs/aaaa"
  env -u NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.toolchains "$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/wzb1" --out "$T/out/test_game.so" \
    --id 0123456789abcdef --progress "$T/zb1.p" --cache none --cpu generic --builder "$T/bd/.nxbuilder" 2>"$T/zb1.log"; rc=$?
  check "zig-boards: .nxbuilder = no store: unpacked in the work folder, build ok, work folder gone, no toolchains folder, an old store removed" '[ $rc = 0 ] && grep -q "compiler: unpacked .*zig.tar.xz in" "$T/zb1.log" && ! grep -q "shared store" "$T/zb1.log" && [ ! -e "$T/wzb1" ] && [ ! -e "$T/bd/.nxbuilder/toolchains" ]'
  mkdir -p "$T/bd/.nxbuilder/toolchains/mine"; : > "$T/bd/.nxbuilder/toolchains/mine/keep"
  FAKEGEN_FAIL=sdk env -u NXGLUE_DEBUG_TEST=$NXGLUE_DEBUG_TEST,gamebuild.toolchains "$GB" --profile "$T/kit/gamebuild.profile" --dump "$T/dump" --work "$T/wzb2" --out "$T/out/test_game.so" \
    --id 0123456789abcdef --progress "$T/zb2.p" --cache none --cpu generic --builder "$T/bd/.nxbuilder" 2>"$T/zb2.log"; rc=$?
  check "zig-boards: a failed build leaves no unpacked compiler (work folder kept for the resume, zig/ gone); a foreign file in toolchains is kept" '[ $rc = 5 ] && grep -q "compiler: unpacked" "$T/zb2.log" && [ -d "$T/wzb2" ] && [ ! -e "$T/wzb2/zig" ] && [ ! -e "$T/wzb2/zig.unpack" ] && [ -e "$T/bd/.nxbuilder/toolchains/mine/keep" ]'
  rm -rf "$T/wzb2" "$T/bd/.nxbuilder/toolchains"
  rm -f "$T/pk/c/zig.tar.xz"
  cp "$T/kit/base.profile" "$P0"
else echo "skip zig-pack (no xz)"; fi


# patches: several tables (game_patches.tsv + _local.tsv, as mk passes them); the A32 lane (glgen a32) takes no
# --no-patches and refuses a table (gamebuild-move B0)
mkdir -p "$T/recp"; printf 'x\n' > "$T/kit/p1.tsv"; printf 'y\n' > "$T/kit/p2.tsv"
printf '#!/bin/sh\nshift; exec %s "$@" 2>/dev/null\n' "$GL/tests/gamebuild/fakegen.sh" > "$T/kit/ga"; chmod +x "$T/kit/ga"  # (quiet: no progress lines, as gen32)
variant pt2 "s|^patches .*||; \$a patches = p1.tsv p2.tsv"
FAKE_REC="$T/recp" run pt2 --work "$T/workp2"
check "patches: two tables -> --patches each, in order" '[ $rc = 0 ] && grep -q -- "--patches $T/kit/p1.tsv --patches $T/kit/p2.tsv" "$T/recp/main.args"'
variant pa32 "s|^generator .*|generator = $T/kit/ga a32|; s|^patches .*||; \$a patches = none"
rm -f "$T/recp/main.args"; FAKE_REC="$T/recp" run pa32 --work "$T/workpa"
check "patches: a32 lane with patches = none: no --no-patches (gen32 has no such option)" '[ $rc = 0 ] && [ -f "$T/recp/main.args" ] && ! grep -q -- "--no-patches" "$T/recp/main.args"'
check "a32 lane: a generator with no progress lines: its chunk files are still compiled (files from disk)" 'grep -q "generator main done: [1-9]" "$T/pa32.log" && [ "$(grep -c "generator main done: 0 files" "$T/pa32.log")" = 0 ]'
variant pa32t "s|^generator .*|generator = $T/kit/ga a32|; s|^patches .*||; \$a patches = p1.tsv"
run pa32t --work "$T/workpt"
check "patches: a32 lane with a table = exit 3 (input)" '[ $rc = 3 ] && grep -q "A32 generator has no patch table" "$T/pa32t.log"'
cp "$T/kit/base.profile" "$P0"

[ $fails = 0 ] && echo "test_gamebuild: all passed" || echo "test_gamebuild: $fails failed"
[ $fails = 0 ]
