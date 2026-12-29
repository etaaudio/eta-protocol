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
# gh api, with $t/github.json as GitHub: {"o/r": {runs (each with its jobs), pulls, statuses, comments, files, heads}}. What isn't there, GitHub
# doesn't answer, nor any call that matches the regex in $t/down. A write goes to $t/log and changes github.json as GitHub would, so a second
# run of the script finds what the first one left. After a write that matches $t/die, the script is killed.
mkdir "$t/bin"; cat > "$t/bin/gh" <<'SH'
#!/usr/bin/env bash
q=.; how=GET; context=; state=; target_url=; shift
while [ $# -gt 0 ]; do case $1 in
  -q) q=$2; shift ;; -X) how=$2; shift ;; -f) case $2 in context=* | state=* | target_url=*) declare "$2" ;; esac; shift ;; --*) ;; *) p=${1#repos/} ;;
esac; shift; done
repo=$(cut -d/ -f1,2 <<< "$p") p=$(cut -d/ -f3- <<< "$p")
echo "$how $repo/$p" >> "$T/calls"
if [ -e "$T/down" ] && grep -qE -f "$T/down" <<< "$how $repo/$p"; then echo "HTTP 502" >&2; exit 1; fi
at=${p%%\?*} status=$(grep -oP '[?&]status=\K[^&]*' <<< "$p") since=$(grep -oP '[?&]created=>=\K[^&]*' <<< "$p")
id=$(cut -d/ -f3 <<< "$at")
db() { jq -c --arg repo "$repo" --arg id "$id" --arg at "$at" --arg s "$status" --arg since "$since" --arg context "$context" --arg state "$state" --arg url "$target_url" "$@" "$T/github.json"; }
if [ "$how" != GET ]; then
  w="$how $([ "$repo" = o/r ] || echo "$repo/")$at${context:+ $context: $state}"; echo "$w" >> "$T/log"
  case $at in
    actions/runs/*/cancel) db '(.[$repo].runs[]|select("\(.id)" == $id and .status != "completed")) |=
      (.status = "completed" | .conclusion = "cancelled" | (.jobs[]|select(.status != "completed")) |= (.status = "completed" | .conclusion = "cancelled"))' ;;
    actions/jobs/*/rerun) db -e '.[$repo].runs[]|select(any(.jobs[]; "\(.id)" == $id))|.status == "completed"' > /dev/null || { echo "HTTP 403" >&2; exit 1; }
      db '(.[$repo].runs[]|select(any(.jobs[]; "\(.id)" == $id))) |= (.status = "queued" | .conclusion = null | .run_attempt += 1
        | (.jobs[]|select("\(.id)" == $id)) |= (.status = "queued" | .conclusion = null | .runner_id = 0 | .created_at = (now|todate)))' ;;
    statuses/*) db '.[$repo].statuses |= [{sha: ($at|ltrimstr("statuses/")), $context, $state, target_url: $url, created_at: (now|todate)}] + .' ;;
    *) db . ;;
  esac > "$T/new" && mv "$T/new" "$T/github.json"
  if [ -e "$T/die" ] && grep -qE -f "$T/die" <<< "$w"; then kill -9 "$PPID"; fi
  exit
fi
a=$(db -e '.[$repo]|select(.)|if $at|test("^actions/(workflows/ci.yml/)?runs$") then
    {workflow_runs: [.runs[]|select((.status == $s or .conclusion == $s) and .created_at >= $since and ($at == "actions/runs" or (.path|endswith("/ci.yml"))))|del(.jobs)]}
  elif $at|test("^actions/runs/[0-9]+/jobs$") then .runs[]|select("\(.id)" == $id)|{jobs}
  elif $at|test("^actions/runs/[0-9]+$") then .runs[]|select("\(.id)" == $id)|del(.jobs)
  elif $at == "pulls" then .pulls
  elif $at|test("^pulls/[0-9]+/files$") then .files
  elif $at|test("^pulls/") then .pulls[]|select("pulls/\(.number)" == $at)
  elif $at|test("^git/ref/heads/") then .heads[$at|ltrimstr("git/ref/heads/")]|select(.)|{object: {sha: .}}
  elif $at|test("/comments$") then .comments
  elif $at|test("^commits/.*/statuses$") then ($at|split("/")[1]) as $sha|[.statuses[]|select(.sha == $sha)]
  else empty end|select(.)') || { echo "HTTP 404" >&2; exit 1; }
jq -rc "$q" <<< "$a"
SH
chmod +x "$t/bin/gh"
export T=$t PATH="$t/bin:$PATH" GITHUB_REPOSITORY=o/r GITHUB_OUTPUT=$t/out GITHUB_SERVER_URL=https://x
bad=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: '$2', not '$3'"; bad=1; fi; }
did() { paste -sd' ' "$t/log" 2>/dev/null; }

ago() { date -u -d "-$1 seconds" +%FT%TZ; }
job() { echo "{\"id\":$1,\"status\":\"$2\",\"conclusion\":$3,\"runner_id\":$4,\"labels\":[\"$5\"],\"created_at\":\"$(ago "$6")\"}"; }
run() {   # <id> <commit> <status> <conclusion> <jobs> [<jq: what else is different>]
  jq -nc --argjson id "$1" --arg sha "$2" --arg s "$3" --arg c "$4" --argjson jobs "[$5]" --arg at "$(ago 1200)" --arg end "$(ago 60)" '{$id, path: ".github/workflows/ci.yml", status: $s,
    conclusion: (if $c == "" then null else $c end), run_attempt: 1, event: "pull_request", head_branch: "b", head_sha: $sha, html_url: "https://x/o/r/actions/runs/\($id)",
    created_at: $at, updated_at: $end, head_repository: {full_name: "o/r"}, repository: {full_name: "o/r"}, pull_requests: [], $jobs}|'"${6:-.}"
}
pr() { jq -nc --argjson n "$1" --arg sha "$2" --arg base "$3" --arg label "${4:-}" '{number: $n, state: "open", head: {sha: $sha}, base: {ref: $base}, labels: [$label|select(. != "")|{name: .}]}'; }
github() {   # <pull requests> <runs> [<jq: what else is different>]
  rm -f "$t/log" "$t/calls" "$t/down" "$t/die"
  jq -n --argjson pulls "[$1]" --argjson runs "[$2]" '{"o/r": {$pulls, $runs, statuses: [], comments: [], heads: {}}}|'"${3:-.}" > "$t/github.json"
}

scope() {   # <what> <expected> <pull request> <its files>
  : > "$GITHUB_OUTPUT"; github "" ""; [ -z "$4" ] || github "" "" ".[\"o/r\"].files = $4"
  PR=$3 IGNORE='*.md windows/driver/* .github/workflows/[!c]*' bash -e "$t/scope.sh" > /dev/null 2>&1
  check "$1" "$(cat "$GITHUB_OUTPUT")" "mac=$2"
}
scope "only files no Mac uses" false 1 '[{"filename":"README.md"},{"filename":"docs/a b.md"},{"filename":"windows/driver/x/y.c"},{"filename":".github/workflows/hygiene.yml"}]'
scope "one file a Mac uses" true 1 '[{"filename":"README.md"},{"filename":"windows/device.h"}]'
scope "the tests' own workflow" true 1 '[{"filename":".github/workflows/ci.yml"}]'
scope "a file moved out of what a Mac uses" true 1 '[{"filename":"docs/x.md","previous_filename":"common/x.c"}]'
scope "a push" true '' '[{"filename":"README.md"}]'
scope "GitHub doesn't answer" true 1 ''
scope "more files than GitHub lists" true 1 '[range(3000)|{filename: "a\(.).md"}]'

again() {   # <what> <expected POSTs> <attempt> <event> <head now> <run's status> <its conclusion> <jobs> [<comments>] [schedule]
  github "$(pr 3 "$5" main)" "$(run 7 s "$6" "$7" "$8" ".run_attempt = $3 | .event = \"$4\" | if .event == \"pull_request\" then .pull_requests = [{number: 3}] else . end")" \
    ".[\"o/r\"] |= (.heads.b = \"$5\" | .comments = [${9:-}])"
  R=repos/o/r RUN=$([ "${10:-}" = schedule ] || echo 7) ATTEMPTS=12 WAIT=600 POLL=0 bash -e "$t/again.sh" > "$t/said" 2>&1; rc=$?
  check "$1" "$(did)" "$2"
}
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
  github "$([ -z "$4" ] || pr 3 "${4#* }" main | jq -c ".state = \"${4% *}\"")" "$(run 7 s in_progress "" "$5")"
  R=repos/o/r GITHUB_RUN_ID=7 PR=$3 SHA=s TRIES=3 POLL=0 bash -e "$t/wait.sh" > /dev/null 2>&1; rc=$?
  check "wait: $1" "$rc $(did)" "0 $2"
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
