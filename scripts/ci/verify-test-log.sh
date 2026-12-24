#!/usr/bin/env bash
# CI: decides from the log of "./build.sh test" whether the run passed (the counterpart of the Windows job's check in
# .github/workflows/ci.yml): no failed check or compiler error, the run reached its end, and no test started without ending (a crash without a word). Compiler errors stop build.sh by themselves.
set -u
log="${1:?usage: verify-test-log.sh <log>}"
bad=$(grep -nE '^\s*FAILED[: ]|^\[ FAIL \]|^ERROR: |checks, [1-9][0-9]* (failed|failures)' "$log")
if [ -n "$bad" ]; then
    while IFS= read -r line; do echo "::error::$line"; done <<< "$bad"
    exit 1
fi
if ! grep -qF '=== All tests passed ===' "$log"; then
    echo '::error::the test run did not reach its end'
    exit 1
fi
last_run=$(grep -nE '^\[ RUN  \]' "$log" | tail -1 | cut -d: -f1)
last_ok=$(grep -nE '^\[  OK  \]' "$log" | tail -1 | cut -d: -f1)
if [ -n "$last_run" ] && { [ -z "$last_ok" ] || [ "$last_ok" -lt "$last_run" ]; }; then
    echo "::error::a test started and did not end: $(sed -n "${last_run}p" "$log")"
    exit 1
fi
echo "the log is clean"
