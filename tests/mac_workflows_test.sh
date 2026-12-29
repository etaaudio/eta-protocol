#!/usr/bin/env bash
# mac-scope.yml and mac-again.yml, their own steps taken out of the files, with a made-up GitHub:   bash tests/mac_workflows_test.sh
# Needs jq and python3 with yaml, as on GitHub's ubuntu-latest.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
python3 - "$here" "$t" <<'PY'
import sys, yaml
here, t = sys.argv[1:]
for name, job in ("scope", "scope"), ("again", "again"):
    open(f"{t}/{name}.sh", "w").write(yaml.safe_load(open(f"{here}/.github/workflows/mac-{name}.yml"))["jobs"][job]["steps"][0]["run"])
PY
# gh api: files.json, jobs.json and head are GitHub's answers (none: GitHub fails); a POST goes to $t/log
mkdir "$t/bin"; cat > "$t/bin/gh" <<'SH'
#!/usr/bin/env bash
q=.; post=; shift
while [ $# -gt 0 ]; do case $1 in -q) q=$2; shift ;; -X) post=$2; shift ;; --*) ;; *) p=$1 ;; esac; shift; done
[ -z "$post" ] || { echo "$post $p" >> "$T/log"; exit; }
case $p in */files*) f=files ;; */jobs*) f=jobs ;; */git/ref/*) f=head ;; esac
[ -e "$T/$f.json" ] || { echo "HTTP 502" >&2; exit 1; }
jq -r "$q" "$T/$f.json"
SH
chmod +x "$t/bin/gh"
export T=$t PATH="$t/bin:$PATH" GITHUB_REPOSITORY=o/r GITHUB_OUTPUT=$t/out
bad=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: '$2', not '$3'"; bad=1; fi; }

scope() {   # <what> <expected> <pull request> <files.json>
  : > "$GITHUB_OUTPUT"; rm -f "$t/files.json"; [ -z "$4" ] || echo "$4" > "$t/files.json"
  PR=$3 IGNORE='*.md windows/driver/* .github/workflows/[!c]*' bash -e "$t/scope.sh" > /dev/null 2>&1
  check "$1" "$(cat "$GITHUB_OUTPUT")" "mac=$2"
}
scope "only files no Mac uses" false 1 '[{"filename":"README.md"},{"filename":"docs/a b.md"},{"filename":"windows/driver/x/y.c"},{"filename":".github/workflows/hygiene.yml"}]'
scope "one file a Mac uses" true 1 '[{"filename":"README.md"},{"filename":"windows/device.h"}]'
scope "the tests' own workflow" true 1 '[{"filename":".github/workflows/ci.yml"}]'
scope "a file moved out of what a Mac uses" true 1 '[{"filename":"docs/x.md","previous_filename":"common/x.c"}]'
scope "a push" true '' '[{"filename":"README.md"}]'
scope "GitHub doesn't answer" true 1 ''
scope "more files than GitHub lists" true 1 "$(jq -nc '[range(3000)|{filename:"a\(.).md"}]')"

again() {   # <what> <expected POST> <attempt> <event> <head now> <jobs>
  rm -f "$t/log"; echo "{\"jobs\":[$6]}" > "$t/jobs.json"; echo "{\"object\":{\"sha\":\"$5\"}}" > "$t/head.json"
  R=repos/o/r RUN=7 ATTEMPT=$3 EVENT=$4 BRANCH=b SHA=s OWN=true ATTEMPTS=12 bash -e "$t/again.sh" > "$t/said" 2>&1; rc=$?
  check "$1" "$(cat "$t/log" 2>/dev/null)" "$2"
}
none='{"id":5,"conclusion":"cancelled","runner_id":0,"labels":["macos-26"]}'
again "no Mac came" "POST repos/o/r/actions/jobs/5/rerun" 1 pull_request s "{\"id\":4,\"conclusion\":\"success\",\"runner_id\":9,\"labels\":[\"ubuntu-latest\"]},$none"
again "no Mac came, on main" "POST repos/o/r/actions/jobs/5/rerun" 1 push other "$none"
again "the tests failed on the Mac" "" 1 push s '{"id":5,"conclusion":"failure","runner_id":3,"labels":["macos-26"]}'
again "cancelled while on the Mac" "" 1 push s '{"id":5,"conclusion":"cancelled","runner_id":3,"labels":["macos-26"]}'
again "our own PC is off" "" 1 push s '{"id":5,"conclusion":"cancelled","runner_id":0,"labels":["self-hosted","eta-win"]}'
again "the pull request has a newer commit" "" 1 pull_request other "$none"
again "no Mac came 12 times" "" 12 push s "$none"
check "and says so" "$rc $(grep -c '::error::' "$t/said")" "1 1"
exit $bad
