#!/usr/bin/env bash
# mac-scope.yml, mac-again.yml and mac-wait.yml, their own steps taken out of the files, with a made-up GitHub:   bash tests/mac_workflows_test.sh
# Needs jq and python3 with yaml, as on GitHub's ubuntu-latest.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
python3 - "$here" "$t" <<'PY'
import sys, yaml
here, t = sys.argv[1:]
for name, job in ("scope", "scope"), ("again", "again"), ("wait", "wait"):
    open(f"{t}/{name}.sh", "w").write(yaml.safe_load(open(f"{here}/.github/workflows/mac-{name}.yml"))["jobs"][job]["steps"][0]["run"])
PY
# gh api: files.json, jobs.json, run.json, runs.json, comments.json, head.json and pull.json are GitHub's answers (none: GitHub fails); a POST or
# PATCH goes to $t/log. A run that was cancelled is completed from then on.
mkdir "$t/bin"; cat > "$t/bin/gh" <<'SH'
#!/usr/bin/env bash
q=.; post=; shift
while [ $# -gt 0 ]; do case $1 in -q) q=$2; shift ;; -X) post=$2; shift ;; -f) shift ;; --*) ;; *) p=$1 ;; esac; shift; done
if [ -n "$post" ]; then
  echo "$post ${p#repos/o/r/}" >> "$T/log"
  case $p in */cancel) jq '.status = "completed" | .conclusion = "cancelled"' "$T/run.json" > "$T/r" && mv "$T/r" "$T/run.json" ;; esac
  exit
fi
case $p in */files*) f=files ;; */jobs*) f=jobs ;; */git/ref/*) f=head ;; */pulls/*) f=pull ;; */comments*) f=comments ;; */ci.yml/runs*status=queued*) f=runs ;; */ci.yml/runs*) f=none ;; */runs/*) f=run ;; esac
[ "$f" != none ] || exit 0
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

again() {   # <what> <expected POSTs> <attempt> <event> <head now> <run's status> <its conclusion> <jobs> [<comments>] [schedule]
  rm -f "$t/log"; echo "{\"jobs\":[$8]}" > "$t/jobs.json"; echo "{\"object\":{\"sha\":\"$5\"}}" > "$t/head.json"; echo "[${9:-}]" > "$t/comments.json"
  echo '{"workflow_runs":[{"id":7}]}' > "$t/runs.json"
  jq -n --arg s "$6" --arg c "$7" --arg e "$4" --argjson a "$3" '{status: $s, conclusion: (if $c == "" then null else $c end), run_attempt: $a, event: $e, head_branch: "b", head_sha: "s",
    head_repository: {full_name: "o/r"}, repository: {full_name: "o/r"}, pull_requests: (if $e == "pull_request" then [{number: 3}] else [] end)}' > "$t/run.json"
  R=repos/o/r RUN=$([ "${10:-}" = schedule ] || echo 7) ATTEMPTS=12 WAIT=600 POLL=0 GITHUB_SERVER_URL=https://x bash -e "$t/again.sh" > "$t/said" 2>&1; rc=$?
  check "$1" "$(paste -sd' ' "$t/log" 2>/dev/null)" "$2"
}
ago() { date -u -d "-$1 seconds" +%FT%TZ; }
job() { echo "{\"id\":$1,\"status\":\"$2\",\"conclusion\":$3,\"runner_id\":$4,\"labels\":[\"$5\"],\"created_at\":\"$(ago "$6")\"}"; }
none=$(job 5 completed '"cancelled"' 0 macos-26 1200) linux=$(job 4 completed '"success"' 9 ubuntu-latest 1200)
again "GitHub gave up on it" "POST actions/jobs/5/rerun POST issues/3/comments" 1 pull_request s completed failure "$linux,$none"
again "a second time: the same comment" "POST actions/jobs/5/rerun PATCH issues/comments/8" 2 pull_request s completed failure "$none" '{"id":6,"body":"hello"},{"id":8,"body":"<!-- mac-again -->\nx"}'
again "on main: no comment" "POST actions/jobs/5/rerun" 1 push other completed failure "$none"
again "11 minutes without a Mac" "POST actions/runs/7/cancel POST actions/jobs/5/rerun POST issues/3/comments" 1 pull_request s in_progress "" "$linux,$(job 5 queued null 0 macos-26 660)" "" schedule
again "9 minutes" "" 1 pull_request s in_progress "" "$linux,$(job 5 queued null 0 macos-26 540)" "" schedule
again "11 minutes, but Linux still runs" "" 1 pull_request s in_progress "" "$(job 4 in_progress null 9 ubuntu-latest 900),$(job 5 queued null 0 macos-26 660)" "" schedule
again "it waits for its turn in a concurrency group" "" 1 pull_request s in_progress "" "$linux,$(job 5 pending null 0 macos-26 900)" "" schedule
again "it runs on a Mac since" "" 1 pull_request s in_progress "" "$(job 5 in_progress null 3 macos-26 900)" "" schedule
again "somebody cancelled the run" "" 1 push s completed cancelled "$none"
again "the tests failed on the Mac" "" 1 push s completed failure "$(job 5 completed '"failure"' 3 macos-26 900)"
again "cancelled while on the Mac" "" 1 push s completed failure "$(job 5 completed '"cancelled"' 3 macos-26 900)"
again "our own PC is off" "" 1 push s completed failure "$(job 5 completed '"cancelled"' 0 eta-win 900)"
again "the pull request has a newer commit" "" 1 pull_request other completed failure "$none"
again "no Mac came 12 times" "" 12 push s completed failure "$none"
check "and says so" "$rc $(grep -c '::error::' "$t/said")" "1 1"

wait_() {   # <what> <expected POSTs> <pull request> <its state and head now> <jobs>
  rm -f "$t/log" "$t/pull.json" "$t/jobs.json"; echo '{}' > "$t/run.json"; [ -z "$5" ] || echo "{\"jobs\":[$5]}" > "$t/jobs.json"
  [ -z "$4" ] || echo "{\"state\":\"${4% *}\",\"head\":{\"sha\":\"${4#* }\"}}" > "$t/pull.json"
  R=repos/o/r GITHUB_RUN_ID=7 PR=$3 SHA=s TRIES=3 POLL=0 bash -e "$t/wait.sh" > /dev/null 2>&1; rc=$?
  check "wait: $1" "$rc $(paste -sd' ' "$t/log" 2>/dev/null)" "0 $2"
}
stop="POST actions/runs/7/cancel"
wait_ "no Mac came" "$stop" 3 "open s" "$linux,$(job 5 queued null 0 macos-26 600)"
wait_ "no Mac came, on main" "$stop" "" "" "$linux,$(job 5 queued null 0 macos-26 600)"
wait_ "a Mac came" "" 3 "open s" "$linux,$(job 5 in_progress null 3 macos-26 60)"
wait_ "it is done already" "" 3 "open s" "$(job 5 completed '"success"' 3 macos-26 60)"
wait_ "a newer commit" "$stop" 3 "open other" "$(job 5 queued null 0 macos-26 5)"
wait_ "the pull request is closed" "$stop" 3 "closed s" "$(job 5 queued null 0 macos-26 5)"
wait_ "GitHub doesn't answer about the pull request" "" 3 "" "$(job 5 in_progress null 3 macos-26 60)"
exit $bad
