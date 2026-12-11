#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p core-dist/vendor/sqljs
"${CXX:-clang++}" -O2 -std=c++17 membership-kernel-test.cpp -o core-dist/membership-kernel-test
"${CXX:-clang++}" -O2 -std=c++17 ontology-dependency-scan-test.cpp raft-node.cpp query-kernel.cpp -pthread -lsqlite3 -lssl -lcrypto -o core-dist/ontology-dependency-scan-test
core-dist/ontology-dependency-scan-test
core-dist/membership-kernel-test
"${CXX:-clang++}" --target=wasm32 -O2 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -Wl,--strip-all raft-node.cpp -o raft-node.wasm
"${CXX:-clang++}" --target=wasm32 -O3 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--strip-all query-kernel.cpp -o query-kernel.wasm
"${CXX:-clang++}" -O3 -std=c++17 query-kernel-native-test.cpp -o core-dist/query-kernel-native-test
core-dist/query-kernel-native-test
"${CXX:-clang++}" --target=wasm32 -O2 -std=c++17 -nostdlib -fno-builtin -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -Wl,--strip-all state-machine.cpp -o state-machine.wasm
"${CXX:-clang++}" -O2 -std=c++17 state-machine-native-test.cpp -lsqlite3 -o core-dist/state-machine-native-test
"${CXX:-clang++}" -O2 -std=c++17 native-runtime.cpp query-kernel.cpp -lsqlite3 -o core-dist/raftdb-local
python3 native-runtime-tests.py core-dist/raftdb-local
python3 native-query-tests.py core-dist/raftdb-local
python3 native-domain-tests.py core-dist/raftdb-local
python3 native-sql-tests.py core-dist/raftdb-local
"${CXX:-clang++}" -O2 -std=c++17 native-raft-runtime.cpp raft-node.cpp query-kernel.cpp -pthread -lsqlite3 -lssl -lcrypto -o core-dist/raftdb-raft-local
python3 native-raft-tests.py core-dist/raftdb-raft-local core-dist/raftdb-local
python3 native-raft-tests.py core-dist/raftdb-raft-local core-dist/raftdb-local --tls
python3 native-client-tests.py core-dist/raftdb-raft-local
python3 native-client-tests.py core-dist/raftdb-raft-local --workflow-publication
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-catalog
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-schema
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-interchange
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-dependencies
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-impact
python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-memory
"${CXX:-clang++}" -O2 -std=c++17 vault-envelope-test.cpp -pthread -lcrypto -lcurl -o core-dist/vault-envelope-test
core-dist/vault-envelope-test
"${CXX:-clang++}" -O2 -std=c++17 -I/usr/include/p11-kit-1 vault-pkcs11-test.cpp -pthread -lcrypto -ldl -o core-dist/vault-pkcs11-test
bash vault-pkcs11-test.sh core-dist/vault-pkcs11-test
python3 native-client-tests.py core-dist/raftdb-raft-local --vault-fixture core-dist/vault-envelope-test
"${CXX:-clang++}" -O2 -std=c++17 -DRAFTDB_DYNAMIC_MEMBERSHIP native-raft-runtime.cpp raft-node.cpp query-kernel.cpp -pthread -lsqlite3 -lssl -lcrypto -o core-dist/raftdb-raft-dynamic
python3 native-membership-tests.py core-dist/raftdb-raft-dynamic
core-dist/state-machine-native-test
cp raft-node.wasm query-kernel.wasm state-machine.wasm core-dist/
cp node_modules/sql.js/dist/sql-wasm.js node_modules/sql.js/dist/sql-wasm.wasm core-dist/vendor/sqljs/
cp node_modules/sql.js/LICENSE core-dist/vendor/sqljs/ || true
