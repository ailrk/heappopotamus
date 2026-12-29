#!/bin/sh
# ci-tested.sh COMMIT JOB...: have these jobs of ci.yml all gone well on COMMIT already, when it was pushed to another branch?
# Or on one of the last before it, if only words and pictures changed since: the changelog is often written last.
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
# is there anything but words between the two?
more_than_words() {
    changed=$(git diff --name-only --no-renames "$1" "$2") || return 0
    printf '%s\n' "$changed" | grep -qE '^(src|tests|web|toys|plugins|lang|tools)/' && return 0
    printf '%s\n' "$changed" | grep -qvE '^(README[^/]*\.md|CHANGELOG\.md|docs/.*|.*\.(png|svg|jpg)|)$'
}
line=$(git rev-list --first-parent -n 8 "$commit" 2> /dev/null) || line=$commit
for one in $line; do
    [ "$one" = "$commit" ] || ! more_than_words "$one" "$commit" || no
    # (a pull request's run tried it joined with master, which is another tree)
    runs=$(ask workflows/ci.yml/runs ".workflow_runs[].id" -f head_sha="$one" -f event=push -f status=success) || no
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
done
no
