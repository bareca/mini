#!/bin/sh
# Test-suite for the Mini compiler.
#   tests/programs/X.mini  [X.in]  -> compiled, run, stdout compared with X.out
#   tests/runtime/X.mini           -> run, stdout+stderr compared with X.out, exit code with X.code (default 1)
#   tests/errors/X.mini            -> compiler stderr compared with X.err, must exit with status 1
#   tests/snapshots/X.mini         -> -l / -t / -s output compared with X.lex / X.ast / X.sem
# Set UPDATE=1 to (re)generate the expected files.
cd "$(dirname "$0")/.." || exit 2
export TZ=UTC            # make the time tests deterministic
MINI=./mini
pass=0; fail=0

check() {   # name expected actual
    if [ -n "$UPDATE" ]; then cp "$3" "$2"; fi
    if cmp -s "$2" "$3"; then pass=$((pass+1)); echo "ok    $1"
    else fail=$((fail+1)); echo "FAIL  $1"; diff "$2" "$3" | head -8; fi
}

TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT

for f in tests/programs/*.mini; do
    n=$(basename "$f" .mini)
    in=/dev/null; [ -f "tests/programs/$n.in" ] && in="tests/programs/$n.in"
    $MINI run "$f" < "$in" > "$TMP/out" 2>"$TMP/err"
    check "program $n" "tests/programs/$n.out" "$TMP/out"
done

for f in tests/runtime/*.mini; do
    n=$(basename "$f" .mini)
    $MINI run "$f" > "$TMP/out" 2>&1 </dev/null; code=$?
    want=1; [ -f "tests/runtime/$n.code" ] && want=$(cat "tests/runtime/$n.code")
    [ -n "$UPDATE" ] && echo $code > "tests/runtime/$n.code"
    check "runtime $n" "tests/runtime/$n.out" "$TMP/out"
    if [ "$code" != "$want" ] && [ -z "$UPDATE" ]; then fail=$((fail+1)); echo "FAIL  runtime $n exit code $code (want $want)"; fi
done

for f in tests/errors/*.mini; do
    n=$(basename "$f" .mini)
    ./minic < "$f" > "$TMP/out" 2> "$TMP/err"; code=$?
    check "errors  $n" "tests/errors/$n.err" "$TMP/err"
    if [ "$code" != 1 ]; then fail=$((fail+1)); echo "FAIL  errors $n exit code $code (want 1)"; fi
done

for f in tests/snapshots/*.mini; do
    n=$(basename "$f" .mini)
    ./minic -l < "$f" > "$TMP/o" 2>&1; check "lex    $n" "tests/snapshots/$n.lex" "$TMP/o"
    ./minic -t < "$f" > "$TMP/o" 2>&1; check "ast    $n" "tests/snapshots/$n.ast" "$TMP/o"
    ./minic -s < "$f" > "$TMP/o" 2>&1; check "sem    $n" "tests/snapshots/$n.sem" "$TMP/o"
done

echo; echo "passed: $pass  failed: $fail"
[ "$fail" -eq 0 ]
