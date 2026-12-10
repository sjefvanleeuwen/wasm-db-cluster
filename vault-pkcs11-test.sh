#!/usr/bin/env bash
set -euo pipefail

test_driver=$1
module=${SOFTHSM_MODULE:-/usr/lib/softhsm/libsofthsm2.so}
token_tool=${SOFTHSM2_UTIL:-softhsm2-util}
state=$(mktemp -d)
trap 'rm -rf -- "$state"' EXIT
mkdir "$state/tokens"
cat > "$state/softhsm.conf" <<EOF
directories.tokendir = $state/tokens
objectstore.backend = file
log.level = ERROR
EOF
export SOFTHSM2_CONF="$state/softhsm.conf"
"$token_tool" --init-token --free --label raftdb-test-vault --so-pin 12345678 --pin 123456 >/dev/null
serial=$("$token_tool" --show-slots | awk '$1=="Serial" && $2=="number:" && $3!="" {print $3}')
test -n "$serial"
printf '123456\n' | "$test_driver" provision "$module" "$serial"
# Preserve a provider-state backup before any secret is sealed or rewrapped.
# This copy is only a disposable SoftHSM fixture; production providers must use
# their supported backup process while the token is safely quiesced.
mkdir -p "$state/backup/tokens"
cp -a "$state/tokens/." "$state/backup/tokens/"
cat > "$state/backup/softhsm.conf" <<EOF
directories.tokendir = $state/backup/tokens
objectstore.backend = file
log.level = ERROR
EOF
printf '123456\n' | "$test_driver" sessions "$module" "$serial"
printf '123456\n' | "$test_driver" seal "$module" "$serial" > "$state/original"
{ printf '123456\n'; cat "$state/original"; } | "$test_driver" rotate "$module" "$serial" > "$state/rotated"
{ printf '123456\n'; cat "$state/rotated" "$state/original"; } | "$test_driver" verify "$module" "$serial"
# Restore the independent token-state copy and verify both key generations.
(
  export SOFTHSM2_CONF="$state/backup/softhsm.conf"
  { printf '123456\n'; cat "$state/rotated" "$state/original"; } | "$test_driver" restore "$module" "$serial"
)
printf '%s\n' 'PASS: persistent PKCS#11 wrapping keys, concurrent sessions, protected attributes, rewrap, token-state restore and retired-version rejection'
