#!/bin/sh
# ci-tested.sh COMMIT JOB...: have these jobs of ci.yml all gone well on COMMIT already, when it was pushed to another branch?
# Prints yes or no. What can't be found out is a no: then it is tested.
set -eu
commit=$1
shift
ask() { # WHAT FILTER [PARAMETER...]
    what=$1 filter=$2
    shift 2
    gh api -X GET "repos/$GITHUB_REPOSITORY/actions/$what" -F per_page=100 "$@" --jq "$filter"
}
no() {
    echo no
    exit
}
# (a pull request's run tried it joined with master, which is another tree)
runs=$(ask workflows/ci.yml/runs ".workflow_runs[].id" -f head_sha="$commit" -f event=push -f status=success) || no
for run in $runs; do
    jobs=$(ask "runs/$run/jobs" '.jobs[] | "\(.conclusion) \(.name)"') || no
    all=yes
    for job; do # one that was skipped there is no success; of a matrix, "JOB (one)" and "JOB (two)", each must be one
        ended=$(echo "$jobs" | awk -v job="$job" '{ how = $1; sub(/^[^ ]* /, "") } $0 == job || index($0, job " (") == 1 { print how }' | sort -u)
        [ "$ended" = success ] || all=no
    done
    if [ "$all" = yes ]; then
        echo "::notice::tested already, not run again: $GITHUB_SERVER_URL/$GITHUB_REPOSITORY/actions/runs/$run" >&2
        echo yes
        exit
    fi
done
no
