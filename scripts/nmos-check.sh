#!/bin/bash
# Runs AMWA's NMOS test suites (nmos-testing, Apache-2.0) against Montage's NMOS Node: IS-04's Node API and
# registration (IS-04-01), IS-05's Connection API (IS-05-01) and the two together (IS-05-02), with the registry found by
# unicast DNS-SD from the test tool's own DNS server. The Node is `montage-cli st2110`, sending colour bars and tone
# on both of ST 2022-7's paths (its senders offering both legs through IS-05) and offering receivers with two legs:
# once with ST 2110-20's uncompressed video and ST 2110-30's PCM, then again with ST 2110-22's JPEG XS (AMWA BCP-006-01's
# flows and senders) and ST 2110-31's AES3 sound.
#
#   sudo scripts/nmos-check.sh build/src/montage-cli <work directory>
#
# Root, as the tool's DNS server listens on port 53 of this computer's address. Exits non-zero when a test fails.
set -euo pipefail
cli=$(realpath "$1")
work=$(realpath -m "$2")
ref=dcd63b03fa4f107803c00c60f4408feb10744849  # (nmos-testing, 22 October 2026)
mkdir -p "$work"
if [ ! -d "$work/nmos-testing" ]; then
    git clone -q https://github.com/AMWA-TV/nmos-testing.git "$work/nmos-testing"
    git -C "$work/nmos-testing" checkout -q "$ref"
fi
[ -x "$work/venv/bin/python" ] || python3 -m venv "$work/venv"
"$work/venv/bin/pip" install -q -r "$work/nmos-testing/requirements.txt"
printf "from . import Config as CONFIG\nCONFIG.DNS_SD_MODE = 'unicast'\n" > "$work/nmos-testing/nmostesting/UserConfig.py"

# Brings the specification repositories the tool reads up to date before it starts, several at a time and each for a
# minute at most (two for one not here yet). The tool does this itself, one after another and with no limit: on a slow
# connection that took all of a suite's 15 minutes, so no test ran (24 December 2026). One that can't be brought up to
# date stays as it was, which the tool allows too; one still missing is left for the tool to fetch.
fetch_spec() {
    local path=cache/$1 url=https://github.com/AMWA-TV/$2.git
    if git --git-dir="$path/.git" rev-parse -q --verify HEAD > /dev/null 2>&1; then
        # (the tool puts each on the version's branch, as fetched here; one it reads as it stands follows here)
        timeout 60 git -C "$path" fetch -q origin || echo "$1: not brought up to date; going on with the copy kept"
        git -C "$path" merge -q --ff-only '@{u}' > /dev/null 2>&1 || true
    else
        rm -rf "$path"
        timeout 120 git clone -q "$url" "$path" || { rm -rf "$path"; echo "$1: not fetched yet"; }
    fi
}
export -f fetch_spec
(
    cd "$work/nmos-testing"
    mkdir -p cache
    "$work/venv/bin/python" -c "
from nmostesting.Config import SPECIFICATIONS
print(*(f'{key} {spec[\"repo\"]}' for key, spec in SPECIFICATIONS.items() if spec['repo']), sep='\n')" |
        xargs -P 6 -L 1 bash -c 'fetch_spec "$@"' _
    # (told when they were last fetched, the tool leaves the ones that are here alone for an hour)
    "$work/venv/bin/python" -I -c "
import datetime, pickle
pickle.dump(datetime.datetime.now(), open('cache/last_pull', 'wb'))"
)

# The address the tool's DNS server and mock registries use: the default route's interface's.
host=$("$work/venv/bin/python" -I -c "import netifaces as n; i = n.gateways()['default'][n.AF_INET][1]; print(n.ifaddresses(i)[n.AF_INET][0]['addr'])")
node=
trap '[ -z "$node" ] || kill $node 2> /dev/null || true' EXIT
# The Node, with what else it is given (the video's coding).
start_node() {
    QT_QPA_PLATFORM=offscreen "$cli" st2110 --mode 720p50 --interface "$host" --nmos-port 8080 --domain testsuite.nmos.tv \
        --dns-server "$host" --seconds 3600 --receivers --interface2 "$host" \
        --video2 239.100.12.1:5004 --audio2 239.100.12.2:5004 --data2 239.100.12.3:5004 --send-interface2 "$host" "$@" > "$work/node.log" 2>&1 &
    node=$!
    sleep 2
}
stop_node() {
    kill $node 2> /dev/null || true
    wait $node 2> /dev/null || true
    node=
    sleep 1
}

failed=0
run() {
    local suite=$1
    shift
    local attempt pause=15 d
    for attempt in 1 2 3 4 5; do
        rm -f "$work/$suite.xml"
        (cd "$work/nmos-testing" && timeout 900 "$work/venv/bin/python" nmos-test.py suite "$suite" "$@" --output "$work/$suite.xml" \
            > "$work/$suite.log" 2>&1) || true
        # (the tool fetches AMWA's specification repositories from GitHub as it starts, a dozen of them one after another:
        # a runner that cannot reach GitHub for a while stops it before any test, so that alone is tried again, waiting
        # longer each time; runners have lost GitHub's name for more than the quarter minute one more try used to allow)
        [ -s "$work/$suite.xml" ] && break
        grep -q "Could not resolve host\|unable to access 'https://github.com" "$work/$suite.log" || break
        [ "$attempt" = 5 ] && break
        echo "$suite: GitHub could not be reached for the specifications; trying again in $pause seconds"
        # (the repositories already fetched stay; one cut off part way, with no commit checked out, starts again)
        for d in "$work/nmos-testing/cache"/*/; do
            [ -d "$d" ] || continue
            { [ -d "$d/.git" ] && git --git-dir="$d/.git" rev-parse -q --verify HEAD > /dev/null 2>&1; } || rm -rf "$d"
        done
        sleep "$pause"
        pause=$((pause * 2))
    done
    if [ ! -s "$work/$suite.xml" ]; then
        # (the tool stopped before writing its report: its own output says why)
        echo "$suite: no report; the test tool's output ends:"
        tail -n 40 "$work/$suite.log"
        failed=1
        return
    fi
    # Passed, or not applicable (no authorisation): anything failing or in error is reported.
    "$work/venv/bin/python" -I - "$work/$suite.xml" "$suite" <<'EOF' || failed=1
import sys
import xml.etree.ElementTree as ET
path, suite = sys.argv[1], sys.argv[2]
passed = skipped = 0
bad = []
for case in ET.parse(path).iter("testcase"):
    problem = case.find("failure") if case.find("failure") is not None else case.find("error")
    if problem is not None:
        bad.append("{}: {}".format(case.get("name"), problem.get("message") or problem.text or ""))
    elif case.find("skipped") is not None:
        skipped += 1
    else:
        passed += 1
print("{}: {} passed, {} not applicable, {} failed".format(suite, passed, skipped, len(bad)))
for b in bad:
    print("  " + b)
sys.exit(1 if bad or passed == 0 else 0)
EOF
}
suites() {
    run IS-04-01 --host "$host" --port 8080 --version v1.3
    run IS-05-01 --host "$host" --port 8080 --version v1.1
    run IS-05-02 --host "$host" "$host" --port 8080 8080 --version v1.3 v1.1
}
start_node
suites
if [ "$failed" -ne 0 ]; then
    echo "The Node's log:"
    cat "$work/node.log"
fi
stop_node
echo "Again with JPEG XS (ST 2110-22) and AES3 (ST 2110-31) senders:"
before=$failed
failed=0
start_node --jpeg-xs 4 --slices --aes3
suites
if [ "$failed" -ne 0 ]; then
    echo "The Node's log:"
    cat "$work/node.log"
fi
stop_node
[ "$before" -eq 0 ] && [ "$failed" -eq 0 ]
