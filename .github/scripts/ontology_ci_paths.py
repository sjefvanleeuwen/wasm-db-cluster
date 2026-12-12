#!/usr/bin/env python3
"""Route only exact ontology and workflow acceptance bundles to focused tests.

Production source, mixed, unknown, empty, and unsupported-event changes select
the full matrix unless they match a complete, explicitly tested acceptance set.
"""
from __future__ import annotations

import os
import subprocess
import sys


FOCUSED = "ontology-fixture"
SETUP = "ontology-ci-setup"
FULL = "full"
FEEL_DECIMAL_ACCEPTANCE = "workflow-feel-decimal-acceptance"
FEEL_DECIMAL_ACCEPTANCE_FILES = {
    "ROADMAP.md",
    "workflow/README.md",
    "workflow/governance.hpp",
    "workflow/native_operation_registry.inc",
    "workflow/native_secured.inc",
    "workflow/publication_tests.py",
    "workflow/tests.cpp",
    "native-client-tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES = {
    "ROADMAP.md",
    "workflow/README.md",
    "workflow/governance.hpp",
    "workflow/publication_tests.py",
    "workflow/tests.cpp",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
CANDIDATE_DMN_ACCEPTANCE = "workflow-candidate-dmn-acceptance"
CANDIDATE_DMN_ACCEPTANCE_FILES = {
    "workflow/README.md",
    "workflow/native_secured.inc",
    "workflow/publication_tests.py",
    "native-client-tests.py",
    "interfaces/mcp/server.mjs",
    "interfaces/mcp/workflow-decision-preview-raft-test.mjs",
    "interfaces/mcp/README.md",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/workflows/workflow-engine.yml",
}
ACTION_RETRY_ACCEPTANCE = "workflow-action-acceptance"
ACTION_RETRY_ACCEPTANCE_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/action_tests.py",
}
TOKEN_BINDING_ACCEPTANCE = "workflow-token-binding-acceptance"
TOKEN_BINDING_ACCEPTANCE_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    "native-client-tests.py",
    "workflow/README.md",
    "workflow/native_secured.inc",
    "workflow/native_token_journal.inc",
    "workflow/token_journal_tests.py",
    "workflow/fixtures/execution/token-output.bpmn",
    "ROADMAP.md",
}
TOKEN_INPUT_ACCEPTANCE_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/README.md",
    "workflow/native_secured.inc",
    "workflow/native_token_journal.inc",
    "workflow/token_journal_tests.py",
    "workflow/fixtures/execution/token-input.bpmn",
    "workflow/fixtures/execution/parallel.bpmn",
    "workflow/fixtures/execution/impact-reachability.bpmn",
    "workflow/fixtures/execution/impact-cycle.bpmn",
    "workflow/fixtures/execution/impact-subprocess.bpmn",
    "ROADMAP.md",
}
DECISION_EVIDENCE_ACCEPTANCE = "workflow-decision-evidence-acceptance"
DECISION_EVIDENCE_ACCEPTANCE_FILES = {
    "workflow/publication_tests.py",
    "native-client-tests.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/action_tests.py",
    "workflow/native_secured.inc",
}
ACTION_ACCEPTANCE = "workflow-action-acceptance"
ACTION_ACCEPTANCE_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/workflows/wasi.yml",
    "native-client-tests.py",
    "workflow/publication_tests.py",
    "workflow/action_tests.py",
    "interfaces/mcp/workflow-action-raft-test.mjs",
}
SETUP_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_MIGRATION = "workflow-migration"
TOKEN_PROGRAM_MIGRATION = "workflow-migration"
WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_FILES = {
    "workflow/migration-preview/acceptance.py",
    "interfaces/mcp/workflow-migration-raft-test.mjs",
}
WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_SETUP = WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
TOKEN_PROGRAM_MIGRATION_FILES = {
    "workflow/native_secured.inc",
    "workflow/migration-preview/acceptance.py",
    "workflow/MIGRATION-PROPOSAL.md",
    "ROADMAP.md",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "interfaces/mcp/server.mjs",
    "interfaces/mcp/workflow-migration-raft-test.mjs",
    "interfaces/mcp/README.md",
    ".github/workflows/workflow-engine.yml",
}
WORKFLOW_MIGRATION_FEATURE_FILES = {
    "workflow/native_secured.inc",
    "workflow/native_migration_relationships.inc",
    "workflow/migration-preview/acceptance.py",
    "workflow/MIGRATION-PROPOSAL.md",
    "ROADMAP.md",
}
WORKFLOW_MIGRATION_SETUP_FILES = WORKFLOW_MIGRATION_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_IMPACT_SETUP = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/pages.yml",
    ".github/workflows/wasi.yml",
}
WORKFLOW_IMPACT_FEATURE = {
    "workflow/native_impact.inc",
    "workflow/native_secured.inc",
    "workflow/token_journal_tests.py",
    "workflow/IMPACT.md",
}
WORKFLOW_OPERATION_IMPACT_ACCEPTANCE = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "ROADMAP.md",
    "workflow/native_impact.inc",
    "workflow/native_secured.inc",
    "workflow/token_journal_tests.py",
    "workflow/fixtures/execution/impact-parallel.bpmn",
    "workflow/IMPACT.md",
}
WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/workflow-engine.yml",
    "interfaces/mcp/workflow-impact-operation-raft-test.mjs",
    "native-client-tests.py",
    "workflow/token_journal_tests.py",
}
WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE = "workflow-external-checkpoint-acceptance"
WORKFLOW_EXTERNAL_CHECKPOINT_SETUP = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_EXTERNAL_CHECKPOINT_FEATURE = {
    "workflow/native_impact.inc",
    "workflow/secured_tests.py",
    "interfaces/mcp/workflow-state-raft-test.mjs",
    "native-client-tests.py",
}
# This exact acceptance bundle includes pending-upload, stale-feed, and forward-sequence-gap projection assertions.
WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP = {
    "workflow/secured_tests.py",
    "workflow/IMPACT.md",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
WORKFLOW_EXTERNAL_CHECKPOINT_MCP_GAP_SETUP = {
    "workflow/secured_tests.py",
    "interfaces/mcp/workflow-state-raft-test.mjs",
    "interfaces/mcp/server.mjs",
    "interfaces/mcp/raft-test.mjs",
    "interfaces/mcp/workflow-impact-contract-test.mjs",
    "interfaces/mcp/README.md",
    "ROADMAP.md",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
ALLOWED = {
    "ONTOLOGY-CATALOG.md",
    "ontology_interchange_tests.py",
    "frontend/unified-browser-test.js",
}
XONE = "ontology-xone-runtime"
XONE_FEATURE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "native-ontology-graph-write.h",
    "native-ontology-interchange.h",
    "native-ontology-validation.h",
    "ontology_interchange_tests.py",
}
XONE_SETUP_FILES = XONE_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
}
OR_ACCEPTANCE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "ontology_interchange_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
TARGET_NODE_BASE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "native-ontology-assertion-import.h",
    "native-ontology-graph-write.h",
    "native-ontology-interchange.h",
    "native-ontology-validation.h",
    "ontology_interchange_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
TARGET_NODE_FILES = TARGET_NODE_BASE_FILES | {"native-ontology-assertions.h"}
AND_FEATURE_FILES = XONE_FEATURE_FILES
AND_SETUP_FILES = AND_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
}
NOT_SETUP_FILES = XONE_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
# The closed profile also changes assertion import dispatch, so include that source path explicitly.
SHACL_CLOSED_FILES = NOT_SETUP_FILES | {"native-ontology-assertion-import.h"}
SHACL_NODE_KIND_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "native-ontology-graph-write.h",
    "native-ontology-interchange.h",
    "native-ontology-validation.h",
    "ontology_interchange_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
}
PATTERN = "ontology-pattern-runtime"
PATTERN_FEATURE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "ontology_interchange_tests.py",
}
PATTERN_SETUP_FILES = PATTERN_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
}
RULE_VERSION = "ontology-rule-version"
RULE_VERSION_FILES = {"ontology_reasoning_tests.py", "ROADMAP.md"}
RULE_VERSION_SETUP = RULE_VERSION_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/workflows/wasi.yml",
}
WORKFLOW_DRAFT_VALIDATION = "workflow-draft-validation"
WORKFLOW_DRAFT_VALIDATION_FILES = {
    "interfaces/workflow-editor/server.mjs",
    "interfaces/workflow-editor/server.test.mjs",
    "native-client-tests.py",
    "native-raft-runtime.cpp",
    "workflow/CMakeLists.txt",
    "workflow/README.md",
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document.hpp",
    "workflow/editor/https_tests.py",
    "workflow/native_operation_registry.inc",
    "workflow/native_secured.inc",
    "workflow/publication_tests.py",
}
WORKFLOW_DRAFT_VALIDATION_SETUP_FILES = WORKFLOW_DRAFT_VALIDATION_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_DRAFT_VALIDATION_TEST_SETUP_FILES = {
    "workflow/publication_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
SYNTRIQ_PUBLISH_BRIDGE = "syntriq-publish-bridge"
SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES = {
    "workflow/editor/syntriq-adapter.mjs",
    "workflow/editor/syntriq-adapter.test.mjs",
    "workflow/editor/SYNTRIQ-INTEGRATION.md",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}


def route(paths: list[str], event: str) -> str:
    """Choose focused only for the exact fixture set or setup bundle."""
    if event != "pull_request" or not paths:
        return FULL
    normalized = {path.replace("\\", "/") for path in paths}
    if len(normalized) != len(paths):
        return FULL
    if normalized == CANDIDATE_DMN_ACCEPTANCE_FILES:
        return CANDIDATE_DMN_ACCEPTANCE
    if normalized == FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES:
        return FEEL_DECIMAL_ACCEPTANCE
    if normalized == FEEL_DECIMAL_ACCEPTANCE_FILES:
        return FEEL_DECIMAL_ACCEPTANCE
    if normalized == ACTION_RETRY_ACCEPTANCE_FILES:
        return ACTION_RETRY_ACCEPTANCE
    if normalized == TOKEN_BINDING_ACCEPTANCE_FILES:
        return TOKEN_BINDING_ACCEPTANCE
    if normalized == TOKEN_INPUT_ACCEPTANCE_FILES:
        return TOKEN_BINDING_ACCEPTANCE
    if normalized == DECISION_EVIDENCE_ACCEPTANCE_FILES:
        return DECISION_EVIDENCE_ACCEPTANCE
    if normalized == ACTION_ACCEPTANCE_FILES:
        return ACTION_ACCEPTANCE
    if normalized == OR_ACCEPTANCE_FILES:
        return XONE
    if normalized == TARGET_NODE_BASE_FILES or normalized == TARGET_NODE_FILES:
        return XONE
    if normalized == SHACL_CLOSED_FILES:
        return XONE
    if event == "pull_request" and normalized == SHACL_NODE_KIND_FILES:
        return XONE
    if normalized == NOT_SETUP_FILES:
        return XONE
    if normalized == AND_SETUP_FILES:
        return XONE
    if normalized == PATTERN_SETUP_FILES:
        return PATTERN
    if normalized == RULE_VERSION_SETUP:
        return RULE_VERSION
    if normalized == WORKFLOW_DRAFT_VALIDATION_TEST_SETUP_FILES:
        return WORKFLOW_DRAFT_VALIDATION
    if normalized == WORKFLOW_DRAFT_VALIDATION_SETUP_FILES:
        return WORKFLOW_DRAFT_VALIDATION
    if normalized == SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES:
        return SYNTRIQ_PUBLISH_BRIDGE
    if normalized == XONE_SETUP_FILES:
        return XONE
    if normalized == WORKFLOW_EXTERNAL_CHECKPOINT_MCP_GAP_SETUP:
        return WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE
    if normalized == WORKFLOW_EXTERNAL_CHECKPOINT_MCP_GAP_SETUP - {"workflow/secured_tests.py"}:
        return WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE
    if normalized == WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP:
        return WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE
    if normalized == WORKFLOW_EXTERNAL_CHECKPOINT_SETUP | WORKFLOW_EXTERNAL_CHECKPOINT_FEATURE:
        return WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE
    if normalized == WORKFLOW_OPERATION_IMPACT_ACCEPTANCE:
        return "workflow-impact"
    if normalized == WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE:
        return "workflow-impact"
    if normalized == WORKFLOW_IMPACT_SETUP | WORKFLOW_IMPACT_FEATURE:
        return "workflow-impact"
    if (normalized == WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_FILES or
            normalized == WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_SETUP):
        return WORKFLOW_MIGRATION
    if normalized == TOKEN_PROGRAM_MIGRATION_FILES:
        return TOKEN_PROGRAM_MIGRATION
    if normalized == WORKFLOW_MIGRATION_FEATURE_FILES or normalized == WORKFLOW_MIGRATION_SETUP_FILES:
        return WORKFLOW_MIGRATION
    if normalized == SETUP_FILES:
        return SETUP
    if normalized == ALLOWED:
        return FOCUSED
    return FULL


def changed_paths(event: str, base: str, head: str) -> list[str]:
    if event != "pull_request" or not base or not head or set(base) == {"0"}:
        return []
    result = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", "-z", f"{base}...{head}"],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return [path.decode("utf-8") for path in result.stdout.split(b"\0") if path]


def self_test() -> None:
    impact_bundle = WORKFLOW_IMPACT_SETUP | WORKFLOW_IMPACT_FEATURE
    external_checkpoint_bundle = WORKFLOW_EXTERNAL_CHECKPOINT_SETUP | WORKFLOW_EXTERNAL_CHECKPOINT_FEATURE
    external_mcp_gap_bundle = WORKFLOW_EXTERNAL_CHECKPOINT_MCP_GAP_SETUP
    external_mcp_tool_bundle = external_mcp_gap_bundle - {"workflow/secured_tests.py"}
    xone_bundle = XONE_SETUP_FILES
    or_bundle = OR_ACCEPTANCE_FILES
    target_node_bundle = TARGET_NODE_FILES
    and_bundle = AND_SETUP_FILES
    not_bundle = NOT_SETUP_FILES
    closed_bundle = SHACL_CLOSED_FILES
    node_kind_bundle = SHACL_NODE_KIND_FILES
    pattern_bundle = PATTERN_SETUP_FILES
    token_program_bundle = TOKEN_PROGRAM_MIGRATION_FILES
    token_migration_acceptance = WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_FILES
    token_migration_acceptance_setup = WORKFLOW_MIGRATION_ACCEPTANCE_ONLY_SETUP
    cases = [
        (sorted(token_migration_acceptance), "pull_request", WORKFLOW_MIGRATION),
        (sorted(token_migration_acceptance_setup), "pull_request", WORKFLOW_MIGRATION),
        (sorted(token_migration_acceptance), "push", FULL),
        (sorted(token_migration_acceptance_setup), "push", FULL),
        (sorted(token_migration_acceptance_setup | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(token_migration_acceptance | {"interfaces/mcp/server.mjs"}), "pull_request", FULL),
        (sorted(token_migration_acceptance_setup - {".github/scripts/workflow_engine_ci_paths.py"}), "pull_request", FULL),
        (sorted(token_program_bundle), "pull_request", TOKEN_PROGRAM_MIGRATION),
        (sorted(token_program_bundle), "push", FULL),
        (sorted(token_program_bundle), "workflow_run", FULL),
        (sorted(token_program_bundle), "workflow_dispatch", FULL),
        (sorted(token_program_bundle - {"workflow/native_secured.inc"}), "pull_request", FULL),
        (sorted(token_program_bundle | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(token_program_bundle) + ["workflow/native_secured.inc"], "pull_request", FULL),
        (sorted(pattern_bundle), "pull_request", PATTERN),
        (sorted(pattern_bundle), "push", FULL),
        (sorted(pattern_bundle - {"ontology_interchange_tests.py"}), "pull_request", FULL),
        (sorted(pattern_bundle | {"unknown-pattern-file"}), "pull_request", FULL),
        (sorted(pattern_bundle) + ["ontology_interchange_tests.py"], "pull_request", FULL),
        (sorted(RULE_VERSION_SETUP), "pull_request", RULE_VERSION),
        (sorted(RULE_VERSION_SETUP), "push", FULL),
        (sorted(RULE_VERSION_SETUP - {"ontology_reasoning_tests.py"}), "pull_request", FULL),
        (sorted(RULE_VERSION_SETUP | {"unknown-rule-file"}), "pull_request", FULL),
        (sorted(RULE_VERSION_SETUP) + ["ROADMAP.md"], "pull_request", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP_FILES), "pull_request", WORKFLOW_DRAFT_VALIDATION),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP_FILES), "push", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP_FILES), "pull_request", WORKFLOW_DRAFT_VALIDATION),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP_FILES), "push", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP_FILES - {"workflow/publication_tests.py"}), "pull_request", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP_FILES | {"unknown-draft-file"}), "pull_request", FULL),
        (sorted(SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES), "pull_request", SYNTRIQ_PUBLISH_BRIDGE),
        (sorted(SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES), "push", FULL),
        (sorted(SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES - {"workflow/editor/syntriq-adapter.test.mjs"}), "pull_request", FULL),
        (sorted(SYNTRIQ_PUBLISH_BRIDGE_SETUP_FILES | {"workflow/editor/unrelated.mjs"}), "pull_request", FULL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP_FILES) + ["workflow/publication_tests.py"], "pull_request", FULL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES), "pull_request", CANDIDATE_DMN_ACCEPTANCE),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES), "push", FULL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES - {"workflow/publication_tests.py"}), "pull_request", FULL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES) + ["workflow/README.md"], "pull_request", FULL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES) + ["workflow/native_secured.inc"], "pull_request", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "pull_request", FEEL_DECIMAL_ACCEPTANCE),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES), "pull_request", FEEL_DECIMAL_ACCEPTANCE),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES), "push", FULL),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES - {"workflow/tests.cpp"}), "pull_request", FULL),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "push", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "workflow_dispatch", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES) + ["ROADMAP.md"], "pull_request", FULL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES - {"workflow/tests.cpp"}), "pull_request", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "pull_request", ACTION_RETRY_ACCEPTANCE),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "push", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "workflow_dispatch", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES - {"workflow/action_tests.py"}), "pull_request", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES) + ["workflow/action_tests.py"], "pull_request", FULL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES), "pull_request", TOKEN_BINDING_ACCEPTANCE),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES), "push", FULL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES - {"workflow/token_journal_tests.py"}), "pull_request", FULL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "pull_request", TOKEN_BINDING_ACCEPTANCE),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "push", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "workflow_dispatch", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES - {"workflow/token_journal_tests.py"}), "pull_request", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES - {"workflow/native_token_journal.inc"}), "pull_request", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES) + ["workflow/token_journal_tests.py"], "pull_request", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "pull_request", DECISION_EVIDENCE_ACCEPTANCE),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "push", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "workflow_dispatch", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES - {"workflow/action_tests.py"}), "pull_request", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES - {"workflow/native_secured.inc"}), "pull_request", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES) + ["workflow/action_tests.py"], "pull_request", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES), "pull_request", ACTION_ACCEPTANCE),
        (sorted(ACTION_ACCEPTANCE_FILES), "push", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES), "workflow_run", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES), "workflow_dispatch", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES) + ["native-client-tests.py"], "pull_request", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES - {"interfaces/mcp/workflow-action-raft-test.mjs"}), "pull_request", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES | {"unrecognized-change.txt"}), "pull_request", FULL),
        (sorted(ACTION_ACCEPTANCE_FILES | {"ROADMAP.md"}), "pull_request", FULL),
        (sorted(or_bundle), "pull_request", XONE),
        (sorted(target_node_bundle), "pull_request", XONE),
        (sorted(TARGET_NODE_BASE_FILES), "pull_request", XONE),
        (sorted(target_node_bundle), "push", FULL),
        (sorted(target_node_bundle), "workflow_run", FULL),
        (sorted(target_node_bundle), "workflow_dispatch", FULL),
        (sorted(target_node_bundle - {"native-ontology-interchange.h"}), "pull_request", FULL),
        (sorted(target_node_bundle | {"unknown-target-node-file"}), "pull_request", FULL),
        (sorted(target_node_bundle) + ["ROADMAP.md"], "pull_request", FULL),
        (sorted(or_bundle), "push", FULL),
        (sorted(or_bundle), "workflow_run", FULL),
        (sorted(or_bundle - {"ontology_interchange_tests.py"}), "pull_request", FULL),
        (sorted(or_bundle | {"unknown-or-file"}), "pull_request", FULL),
        (sorted(or_bundle) + ["ontology_interchange_tests.py"], "pull_request", FULL),
        (sorted(xone_bundle), "pull_request", XONE),
        (sorted(xone_bundle), "push", FULL),
        (sorted(xone_bundle - {"native-ontology-interchange.h"}), "pull_request", FULL),
        (sorted(xone_bundle | {"unexpected-change.txt"}), "pull_request", FULL),
        (sorted(xone_bundle) + ["native-ontology-interchange.h"], "pull_request", FULL),
        (sorted(closed_bundle), "pull_request", XONE),
        (sorted(closed_bundle), "push", FULL),
        (sorted(closed_bundle - {"native-ontology-assertion-import.h"}), "pull_request", XONE),
        (sorted(closed_bundle - {"native-ontology-graph-write.h"}), "pull_request", FULL),
        (sorted(closed_bundle | {"unknown-closed-file"}), "pull_request", FULL),
        (sorted(node_kind_bundle), "pull_request", XONE),
        (sorted(node_kind_bundle), "push", FULL),
        (sorted(node_kind_bundle - {"native-ontology-interchange.h"}), "pull_request", FULL),
        (sorted(node_kind_bundle | {"unknown-node-kind-file"}), "pull_request", FULL),
        (sorted(not_bundle), "pull_request", XONE),
        (sorted(not_bundle), "push", FULL),
        (sorted(not_bundle - {"ontology_interchange_tests.py"}), "pull_request", FULL),
        (sorted(not_bundle | {"native-ontology-assertions.h"}), "pull_request", FULL),
        (sorted(not_bundle | {"workflow/native_impact.inc"}), "pull_request", FULL),
        (sorted(not_bundle) + ["ROADMAP.md"], "pull_request", FULL),
        (sorted(and_bundle), "pull_request", XONE),
        (sorted(and_bundle), "push", FULL),
        (sorted(and_bundle - {"native-ontology-interchange.h"}), "pull_request", FULL),
        (sorted(and_bundle | {"unknown-and-file"}), "pull_request", FULL),
        (sorted(and_bundle) + ["native-ontology-interchange.h"], "pull_request", FULL),
        (sorted(WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP), "pull_request", WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE),
        (sorted(WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP), "push", FULL),
        (sorted(WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP - {"workflow/secured_tests.py"}), "pull_request", FULL),
        (sorted(WORKFLOW_EXTERNAL_CHECKPOINT_TEST_SETUP | {"workflow/native_impact.inc"}), "pull_request", FULL),
        (sorted(external_mcp_gap_bundle), "pull_request", WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE),
        (sorted(external_mcp_tool_bundle), "pull_request", WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE),
        (sorted(external_mcp_gap_bundle), "push", FULL),
        (sorted(external_mcp_gap_bundle - {"interfaces/mcp/workflow-state-raft-test.mjs"}), "pull_request", FULL),
        (sorted(external_mcp_tool_bundle | {"workflow/secured_tests.py", "unknown-feed-test.py"}), "pull_request", FULL),
        (sorted(external_mcp_gap_bundle | {"workflow/native_impact.inc"}), "pull_request", FULL),
        (sorted(external_checkpoint_bundle), "pull_request", WORKFLOW_EXTERNAL_CHECKPOINT_ACCEPTANCE),
        (sorted(external_checkpoint_bundle), "push", FULL),
        (sorted(external_checkpoint_bundle - {"workflow/secured_tests.py"}), "pull_request", FULL),
        (sorted(external_checkpoint_bundle | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(impact_bundle), "pull_request", "workflow-impact"),
        (sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE), "pull_request", "workflow-impact"),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE), "pull_request", "workflow-impact"),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE - {"native-client-tests.py"}), "pull_request", FULL),
        (sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE - {"workflow/native_impact.inc"}), "pull_request", FULL),
        (sorted(impact_bundle), "push", FULL),
        (sorted(impact_bundle - {"workflow/native_impact.inc"}), "pull_request", FULL),
        (sorted(impact_bundle | {"workflow/unrelated.cpp"}), "pull_request", FULL),
        (sorted(WORKFLOW_MIGRATION_FEATURE_FILES), "pull_request", WORKFLOW_MIGRATION),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES), "pull_request", WORKFLOW_MIGRATION),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES | {"native-ontology-impact.h"}),
         "pull_request", FULL),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES - {".github/workflows/pages.yml"}),
         "pull_request", FULL),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES) + [".github/workflows/pages.yml"],
         "pull_request", FULL),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES), "push", FULL),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES), "workflow_run", FULL),
        (sorted(WORKFLOW_MIGRATION_SETUP_FILES), "workflow_dispatch", FULL),
        (["ONTOLOGY-CATALOG.md", "ontology_interchange_tests.py",
          "frontend/unified-browser-test.js"], "pull_request", FOCUSED),
        (["ontology_interchange_tests.py"], "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md", "ontology_interchange_tests.py"], "pull_request", FULL),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml",
          ".github/workflows/pages.yml"], "pull_request", SETUP),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml"],
         "pull_request", FULL),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml",
          ".github/workflows/pages.yml", "native-ontology-interchange.h"],
         "pull_request", FULL),
        (["native-ontology-interchange.h", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md", "ROADMAP.md", "frontend/unified-browser-test.js",
          "native-ontology-graph-write.h", "native-ontology-interchange.h",
          "native-ontology-validation.h", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["frontend/unified-browser-test.js", "frontend/unified-engine.cpp"],
         "pull_request", FULL),
        ([".github/workflows/core.yml", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md"], "pull_request", FULL),
        (["frontend/unified-browser-test.js"], "push", FULL),
        (["unexpected.txt"], "pull_request", FULL),
        ([], "pull_request", FULL),
    ]
    for paths, event, expected in cases:
        actual = route(paths, event)
        if actual != expected:
            raise AssertionError(f"{event} {paths}: expected {expected}, got {actual}")


def main() -> int:
    if "--self-test" in sys.argv:
        self_test()
        print("Ontology CI path routing self-test passed.")
        return 0

    event = os.environ.get("GITHUB_EVENT_NAME", "")
    base = os.environ.get("BASE_SHA", "")
    head = os.environ.get("HEAD_SHA", "")
    try:
        paths = changed_paths(event, base, head)
    except Exception as exc:
        print(f"Path classification failed; selecting full matrix: {exc}", file=sys.stderr)
        paths = []
    scope = route(paths, event)
    print(f"Changed paths: {paths}", file=sys.stderr)
    print(f"Selected CI scope: {scope}", file=sys.stderr)
    output = os.environ.get("GITHUB_OUTPUT")
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            stream.write(f"scope={scope}\n")
    else:
        print(f"scope={scope}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

