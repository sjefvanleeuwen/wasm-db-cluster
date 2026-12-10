#!/usr/bin/env bash
# Run only in isolated Linux CI with root network namespace capability.
set -euo pipefail
if [ "$#" -ne 1 ] && [ "$#" -ne 3 ]; then
  echo "Usage: $0 TLS_PEER_TEST [RAFT_HOST STANDALONE_HOST]" >&2
  exit 1
fi
binary="$(realpath "$1")"
work="$(mktemp -d)"
prefix="rid$$-"
ns0="${prefix}0"; ns1="${prefix}1"
bridge="rib$$"
pid0=""; pid1=""
cleanup() {
  if [ -n "$pid0" ]; then kill "$pid0" 2>/dev/null || true; fi
  if [ -n "$pid1" ]; then kill "$pid1" 2>/dev/null || true; fi
  for i in 0 1 2; do
    ip netns del "${prefix}$i" 2>/dev/null || true
    rm -rf "/etc/netns/${prefix}$i"
  done
  ip link del "$bridge" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT
[ "$(id -u)" -eq 0 ] || { echo "Network namespace test requires root" >&2; exit 1; }
umask 077
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj '/CN=Namespace Test CA' -keyout "$work/ca.key" -out "$work/ca.pem" >/dev/null 2>&1
for i in 0 1 2 3 4 5 6; do
  openssl req -newkey rsa:2048 -nodes -subj "/CN=Namespace node $i" -keyout "$work/node$i.key" -out "$work/node$i.csr" >/dev/null 2>&1
  openssl x509 -req -in "$work/node$i.csr" -CA "$work/ca.pem" -CAkey "$work/ca.key" -CAcreateserial -days 1 -out "$work/node$i.pem" >/dev/null 2>&1
done
ip link add "$bridge" type bridge
ip link set "$bridge" up
for i in 0 1 2; do
  ns="${prefix}$i"; v="riv${i}-$$"
  ip netns add "$ns"
  ip link add "$v" type veth peer name eth0 netns "$ns"
  ip link set "$v" master "$bridge"
  ip link set "$v" up
  ip -n "$ns" link set lo up
  ip -n "$ns" addr add "10.243.77.$((i+2))/24" dev eth0
  ip -n "$ns" link set eth0 up
  mkdir -p "/etc/netns/$ns"
  printf '127.0.0.1 localhost\n10.243.77.2 node0.raftdb.test\n10.243.77.3 node1.raftdb.test\n10.243.77.4 node2.raftdb.test\n' > "/etc/netns/$ns/hosts"
done
port=20443
export RAFTDB_CLUSTER_ID="$(printf '%064d' 1)"
export RAFTDB_PEER_ENDPOINTS="node0.raftdb.test:$port,node1.raftdb.test:$port,node2.raftdb.test:$port,10.243.77.5:$port,10.243.77.6:$port,10.243.77.7:$port,10.243.77.8:$port"
unset RAFTDB_ROTATION_EXPERIMENT
RAFTDB_PEER_BIND="10.243.77.2:$port" ip netns exec "$ns0" "$binary" 0 "$work" "$port" & pid0=$!
RAFTDB_PEER_BIND="10.243.77.3:$port" ip netns exec "$ns1" "$binary" 1 "$work" "$port" & pid1=$!
wait "$pid0"; pid0=""
wait "$pid1"; pid1=""
if [ "$#" -eq 3 ]; then
  export RAFTDB_TEST_NETNS_PREFIX="$prefix"
  export RAFTDB_TEST_NAMESPACE_BINDS="10.243.77.2:$port,10.243.77.3:$port,10.243.77.4:$port"
  python3 "$(dirname "$0")/native-raft-tests.py" "$2" "$3" --tls
fi
