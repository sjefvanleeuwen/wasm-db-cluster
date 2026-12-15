#!/usr/bin/env python3
"""Route Workflow Engine CI jobs conservatively from the changed file set."""
from __future__ import annotations

import os
import subprocess
import sys


ALL = {"native": True, "browser": True, "wasi": True, "ode": True,
       "migration_preview": True, "workflow_migration_map": False,
       "workflow_token_binding": True, "workflow_document_focus": False}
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
FEEL_DECIMAL_MCP_ACCEPTANCE_FILES = {
    "ROADMAP.md",
    "interfaces/mcp/README.md",
    "interfaces/mcp/workflow-decision-preview-raft-test.mjs",
    "native-client-tests.py",
    "workflow/CMakeLists.txt",
    "workflow/publication_tests.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/workflow-engine.yml",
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
ACTION_ACCEPTANCE = "workflow-action-acceptance"
ACTION_RETRY_ACCEPTANCE_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/action_tests.py",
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
EXTERNAL_CHECKPOINT_ACCEPTANCE = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    "interfaces/mcp/workflow-state-raft-test.mjs",
    "native-client-tests.py",
    "workflow/native_impact.inc",
    "workflow/secured_tests.py",
}
EXTERNAL_REACHABILITY_ACCEPTANCE = {
    ".github/scripts/workflow_engine_ci_paths.py",
    "ROADMAP.md",
    "workflow/native_impact.inc",
    "workflow/token_journal_tests.py",
    "workflow/IMPACT.md",
}
# Keep pending, stale, and forward-sequence-gap projection checks on the focused native acceptance route.
EXTERNAL_CHECKPOINT_TEST_SETUP = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/secured_tests.py",
    "workflow/IMPACT.md",
}
EXTERNAL_CHECKPOINT_MCP_GAP_SETUP = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/secured_tests.py",
    "interfaces/mcp/workflow-state-raft-test.mjs",
    "interfaces/mcp/server.mjs",
    "interfaces/mcp/raft-test.mjs",
    "interfaces/mcp/workflow-impact-contract-test.mjs",
    "interfaces/mcp/README.md",
    "ROADMAP.md",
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
MCP_MIGRATION_IDEMPOTENCY_FILES = {
    "workflow/migration-preview/acceptance.py",
    "interfaces/mcp/workflow-migration-raft-test.mjs",
}
MIGRATION_PREVIEW_SETUP = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/migration-preview/acceptance.py",
    "interfaces/mcp/workflow-migration-raft-test.mjs",
}
MIGRATION_MAPPING_FEATURE = {
    "workflow/native_secured.inc",
    "workflow/native_migration_relationships.inc",
    "workflow/migration-preview/acceptance.py",
    "workflow/MIGRATION-PROPOSAL.md",
    "ROADMAP.md",
}
MIGRATION_MAPPING_SETUP = MIGRATION_MAPPING_FEATURE | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_IMPACT_SETUP = {
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/workflows/wasi.yml",
}
WORKFLOW_IMPACT_FEATURE = {
    "workflow/native_impact.inc",
    "workflow/native_secured.inc",
    "workflow/token_journal_tests.py",
    "workflow/fixtures/execution/impact-parallel.bpmn",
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
XONE_FEATURE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "native-ontology-graph-write.h",
    "native-ontology-interchange.h",
    "native-ontology-validation.h",
    "ontology_interchange_tests.py",
}
WORKFLOW_XONE_SETUP = WORKFLOW_IMPACT_SETUP
OR_ONLY_ACCEPTANCE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "ontology_interchange_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
OR_ONLY_ACCEPTANCE_TARGET = {
    "native": False, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_impact": False, "ontology_xone": True,
    "ontology_pattern": False, "ontology_rule_version": False,
}
TARGET_NODE_BASE_ACCEPTANCE_FILES = {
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
TARGET_NODE_ACCEPTANCE_FILES = TARGET_NODE_BASE_ACCEPTANCE_FILES | {"native-ontology-assertions.h"}
TARGET_NODE_ACCEPTANCE_TARGET = OR_ONLY_ACCEPTANCE_TARGET.copy()
AND_FEATURE_FILES = XONE_FEATURE_FILES
WORKFLOW_AND_SETUP = AND_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/wasi.yml",
}
WORKFLOW_NOT_SETUP = XONE_FEATURE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
# Closed validation also changes assertion import dispatch; keep it in the focused bundle.
SHACL_CLOSED_ACCEPTANCE_FILES = WORKFLOW_NOT_SETUP | {"native-ontology-assertion-import.h"}
SHACL_NODE_KIND_ACCEPTANCE_FILES = WORKFLOW_NOT_SETUP | {".github/workflows/wasi.yml"}
PATTERN_FEATURE_FILES = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "ontology_interchange_tests.py",
}
WORKFLOW_PATTERN_SETUP = WORKFLOW_IMPACT_SETUP
RULE_VERSION_FILES = {"ontology_reasoning_tests.py", "ROADMAP.md"}
RULE_VERSION_SETUP = RULE_VERSION_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
    ".github/workflows/wasi.yml",
}
RULE_VERSION_TARGET = {"native": False, "browser": False, "wasi": False, "ode": False,
                       "migration_preview": False, "workflow_impact": False, "ontology_xone": False,
                       "ontology_pattern": False, "ontology_rule_version": True}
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
WORKFLOW_DRAFT_VALIDATION_SETUP = WORKFLOW_DRAFT_VALIDATION_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
WORKFLOW_DRAFT_VALIDATION_TEST_SETUP = {
    "workflow/publication_tests.py",
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
}
WORKFLOW_DRAFT_VALIDATION_TARGET = {
    "native": False, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_impact": False,
}
SYNTRIQ_PUBLISH_ACCEPTANCE_FILES = {
    "workflow/editor/syntriq-adapter.mjs",
    "workflow/editor/syntriq-adapter.test.mjs",
    "workflow/editor/SYNTRIQ-INTEGRATION.md",
}
SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP = SYNTRIQ_PUBLISH_ACCEPTANCE_FILES | {
    ".github/scripts/ontology_ci_paths.py",
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
SYNTRIQ_PUBLISH_ACCEPTANCE_TARGET = {
    "native": False, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_impact": False,
    "workflow_token_binding": False, "workflow_execution_focus": False,
    "syntriq_publish_acceptance": True,
}
WORKFLOW_EXECUTION_FOCUS_FILES = {
    "workflow/bpmn_execution.cpp",
    "workflow/bpmn_execution.hpp",
    "workflow/bpmn_execution_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/execution-check/trace.test.js",
    "workflow/editor/MODELING-COVERAGE.md",
}
WORKFLOW_EXECUTION_FOCUS_SETUP = WORKFLOW_EXECUTION_FOCUS_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
WORKFLOW_EXECUTION_FOCUS_CODE_SETUP = WORKFLOW_EXECUTION_FOCUS_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
WORKFLOW_EXECUTION_FOCUS_TARGET = {
    "native": True, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_execution_focus": True,
}
ERROR_BOUNDARY_ACCEPTANCE_FILES = {
    "workflow/bpmn_execution.cpp",
    "workflow/bpmn_execution_tests.cpp",
    "workflow/fixtures/execution/error-boundary-subprocess.bpmn",
    "workflow/fixtures/execution/error-boundary-call.bpmn",
    "workflow/fixtures/execution/error-boundary-message-collision.bpmn",
    "workflow/BPMN-CONFORMANCE.md",
    "ROADMAP.md",
}
ERROR_BOUNDARY_ACCEPTANCE_SETUP = ERROR_BOUNDARY_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
ERROR_BOUNDARY_ACCEPTANCE = {
    "native": True, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_execution_focus": True,
}
CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE_FILES = {
    "workflow/bpmn_execution.cpp",
    "workflow/bpmn_execution_tests.cpp",
    "workflow/fixtures/execution/call-activity-standard-loop.bpmn",
    "workflow/BPMN-CONFORMANCE.md",
    "ROADMAP.md",
}
CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE_SETUP = CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE = {
    "native": True, "browser": False, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_execution_focus": True,
}
CALL_ACTIVITY_STANDARD_LOOP_REFERENCE_ACCEPTANCE_FILES = {
    "ROADMAP.md",
    "workflow/BPMN-CONFORMANCE.md",
    "workflow/execution-check/call-activity-standard-loop-reference.test.js",
    "workflow/execution-check/trace.test.js",
    "workflow/fixtures/execution/call-activity-standard-loop-unrolled.bpmn",
}
CALL_ACTIVITY_STANDARD_LOOP_REFERENCE_ACCEPTANCE_SETUP = CALL_ACTIVITY_STANDARD_LOOP_REFERENCE_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE_FILES = {
    "workflow/bpmn_execution_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.test.cjs",
}
CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE_SETUP = CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_execution_focus": True,
}
CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_FILES = {
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.test.cjs",
}
CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP = CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
    ".github/workflows/workflow-engine.yml",
}
CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_document_focus": True,
}
CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_FILES = {
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.js",
    "workflow/editor/editor.test.cjs",
    "workflow/editor/fixtures/choreography-inclusive-visibility.bpmn",
    "workflow/editor/fixtures/choreography-inclusive-nested-visibility.bpmn",
    "workflow/editor/fixtures/choreography-inclusive-gateways.bpmn",
}
CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP = CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_document_focus": True,
}
CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES = {
    ".github/scripts/workflow_engine_ci_paths.py",
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document_tests.cpp",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.js",
    "workflow/editor/editor.test.cjs",
    "workflow/editor/fixtures/README.md",
    "workflow/editor/fixtures/choreography-inclusive-split-roles.bpmn",
    "workflow/editor/fixtures/choreography-inclusive-split-import/booking.bpmn",
    "workflow/editor/fixtures/choreography-inclusive-split-import/library.bpmn",
}
CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_document_focus": True,
}
CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE_FILES = {
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.test.cjs",
    "workflow/editor/fixtures/README.md",
    "workflow/editor/fixtures/choreography-inclusive-call-visibility/booking.bpmn",
    "workflow/editor/fixtures/choreography-inclusive-call-visibility/library.bpmn",
}
CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE_SETUP = CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": True, "ode": False,
    "migration_preview": False, "workflow_document_focus": True,
}
CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_FILES = {
    "workflow/bpmn_document.cpp",
    "workflow/bpmn_document_tests.cpp",
    "workflow/editor/MODELING-COVERAGE.md",
    "workflow/editor/choreography.js",
    "workflow/editor/editor.js",
    "workflow/editor/editor.test.cjs",
    "workflow/editor/fixtures/choreography-conditional-event-visibility.bpmn",
    "workflow/editor/fixtures/choreography-conditional-event-hidden.bpmn",
    "workflow/editor/fixtures/choreography-conditional-event-loop.bpmn",
    "workflow/editor/fixtures/choreography-conditional-event-call-inheritance.bpmn",
}
CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP = CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_FILES | {
    ".github/scripts/workflow_engine_ci_paths.py",
}
CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE = {
    "native": True, "browser": True, "wasi": False, "ode": False,
    "migration_preview": False, "workflow_document_focus": True,
}
def is_editor_file(path: str) -> bool:
    return path.startswith("workflow/editor/") or path in {
        "workflow/browser_smoke.cjs",
        "workflow/browser_smoke.html",
    }


def is_execution_fixture(path: str) -> bool:
    return path.startswith("workflow/fixtures/execution/")


def is_extension_test(path: str) -> bool:
    return path in {
        "workflow/extension_tests.cpp",
        "workflow/choreography_message_tests.cpp",
    }


def is_bpmn_file(path: str) -> bool:
    if path == "workflow/bpmn_message.hpp":
        return True
    if path.startswith(("workflow/bpel-check/", "workflow/fixtures/bpel/")):
        return True
    if not path.startswith("workflow/"):
        return False
    name = path.rsplit("/", 1)[-1]
    return name.startswith(("bpmn_", "bpmn-", "model_"))


def route(paths: list[str], event: str) -> dict[str, bool]:
    """Unknown, mixed, and empty changes fail open to the full CI matrix."""
    if event not in {"pull_request", "push"} or not paths:
        return ALL.copy()

    normalized = {path.replace("\\", "/") for path in paths}
    if len(normalized) != len(paths):
        return ALL.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE_SETUP:
        return CHOREOGRAPHY_INCLUSIVE_CALL_VISIBILITY_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES:
        return CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP:
        return CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP:
        return CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP:
        return CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE_SETUP:
        return CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == WORKFLOW_EXECUTION_FOCUS_SETUP:
        return WORKFLOW_EXECUTION_FOCUS_TARGET.copy()
    if event == "pull_request" and normalized == WORKFLOW_EXECUTION_FOCUS_CODE_SETUP:
        return WORKFLOW_EXECUTION_FOCUS_TARGET.copy()
    if event == "pull_request" and normalized == ERROR_BOUNDARY_ACCEPTANCE_SETUP:
        return ERROR_BOUNDARY_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE_SETUP:
        return CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE.copy()
    if event == "pull_request" and normalized == CALL_ACTIVITY_STANDARD_LOOP_REFERENCE_ACCEPTANCE_SETUP:
        return WORKFLOW_EXECUTION_FOCUS_TARGET.copy()
    if event == "pull_request" and normalized == FEEL_DECIMAL_MCP_ACCEPTANCE_FILES:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False,
                "workflow_candidate_dmn": True, "workflow_feel_decimal": True}
    if event == "pull_request" and normalized == CANDIDATE_DMN_ACCEPTANCE_FILES:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "workflow_candidate_dmn": True}
    if event == "pull_request" and normalized == FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "workflow_feel_decimal": True}
    if event == "pull_request" and normalized == FEEL_DECIMAL_ACCEPTANCE_FILES:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "workflow_feel_decimal": True}
    if event == "pull_request" and normalized == ACTION_RETRY_ACCEPTANCE_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False}
    if event == "pull_request" and normalized == TOKEN_INPUT_ACCEPTANCE_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False,
                "workflow_token_binding": True}
    if event == "pull_request" and normalized == TOKEN_BINDING_ACCEPTANCE_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False,
                "workflow_token_binding": True}
    if event == "pull_request" and normalized == DECISION_EVIDENCE_ACCEPTANCE_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False}
    if event == "pull_request" and normalized == ACTION_ACCEPTANCE_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False}
    if event == "pull_request" and normalized == SHACL_CLOSED_ACCEPTANCE_FILES:
        return OR_ONLY_ACCEPTANCE_TARGET.copy()
    if event == "pull_request" and normalized == SHACL_NODE_KIND_ACCEPTANCE_FILES:
        return OR_ONLY_ACCEPTANCE_TARGET.copy()
    if event == "pull_request" and normalized == WORKFLOW_DRAFT_VALIDATION_TEST_SETUP:
        return WORKFLOW_DRAFT_VALIDATION_TARGET.copy()
    if event == "pull_request" and normalized == WORKFLOW_DRAFT_VALIDATION_SETUP:
        return WORKFLOW_DRAFT_VALIDATION_TARGET.copy()
    if event == "pull_request" and normalized == SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP:
        return SYNTRIQ_PUBLISH_ACCEPTANCE_TARGET.copy()
    if event == "pull_request" and normalized == RULE_VERSION_SETUP:
        return RULE_VERSION_TARGET.copy()
    if event == "pull_request" and (normalized == TARGET_NODE_BASE_ACCEPTANCE_FILES or normalized == TARGET_NODE_ACCEPTANCE_FILES):
        return TARGET_NODE_ACCEPTANCE_TARGET.copy()
    if event == "pull_request" and normalized == OR_ONLY_ACCEPTANCE_FILES:
        return OR_ONLY_ACCEPTANCE_TARGET.copy()
    pattern_bundle = WORKFLOW_PATTERN_SETUP | PATTERN_FEATURE_FILES
    if event == "pull_request" and normalized == pattern_bundle:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "ontology_xone": False,
                "ontology_pattern": True}
    and_bundle = WORKFLOW_AND_SETUP
    not_bundle = WORKFLOW_NOT_SETUP
    if event == "pull_request" and normalized == not_bundle:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "ontology_xone": True}
    if event == "pull_request" and normalized == and_bundle:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "ontology_xone": True}
    xone_bundle = WORKFLOW_XONE_SETUP | XONE_FEATURE_FILES
    if event == "pull_request" and normalized == xone_bundle:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": False, "ontology_xone": True}

    if event == "pull_request" and normalized == EXTERNAL_REACHABILITY_ACCEPTANCE:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}

    impact_bundle = WORKFLOW_IMPACT_SETUP | WORKFLOW_IMPACT_FEATURE
    if event == "pull_request" and normalized == WORKFLOW_OPERATION_IMPACT_ACCEPTANCE:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}
    if event == "pull_request" and normalized == WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}
    if event == "pull_request" and normalized == impact_bundle:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}

    if event == "pull_request" and normalized == EXTERNAL_CHECKPOINT_MCP_GAP_SETUP:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}
    if event == "pull_request" and normalized == EXTERNAL_CHECKPOINT_MCP_GAP_SETUP - {"workflow/secured_tests.py"}:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}

    if event == "pull_request" and normalized == EXTERNAL_CHECKPOINT_TEST_SETUP:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}

    if event == "pull_request" and normalized == EXTERNAL_CHECKPOINT_ACCEPTANCE:
        return {"native": True, "browser": False, "wasi": False, "ode": False,
                "migration_preview": False, "workflow_impact": True}

    if event == "pull_request" and normalized == TOKEN_PROGRAM_MIGRATION_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": True}

    if event == "pull_request" and (normalized == MIGRATION_MAPPING_FEATURE or normalized == MIGRATION_MAPPING_SETUP):
        return {"native": False, "browser": False, "wasi": True, "ode": False,
                "migration_preview": True, "workflow_migration_map": True}

    if event == "pull_request" and normalized == MCP_MIGRATION_IDEMPOTENCY_FILES:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": True}

    if event == "pull_request" and normalized == MIGRATION_PREVIEW_SETUP:
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": True}

    if (event == "pull_request" and
            normalized == {"workflow/migration-preview/acceptance.py"}):
        return {"native": False, "browser": False, "wasi": False, "ode": False,
                "migration_preview": True}

    if all(is_editor_file(path) for path in paths):
        return {"native": False, "browser": True, "wasi": False, "ode": False,
                "migration_preview": False}

    if all(is_execution_fixture(path) for path in paths):
        return {"native": True, "browser": True, "wasi": False, "ode": False,
                "migration_preview": False}

    if all(is_extension_test(path) for path in paths):
        return {
            "native": True,
            "browser": "workflow/extension_tests.cpp" in paths,
            "wasi": True,
            "ode": False,
            "migration_preview": False,
        }

    if all(is_bpmn_file(path) for path in paths):
        return {
            "native": True,
            "browser": False,
            "wasi": "workflow/bpmn_message.hpp" in paths,
            "ode": True,
            "migration_preview": False,
        }

    return ALL.copy()


def changed_paths(event: str, base: str, head: str) -> list[str]:
    if event == "workflow_dispatch":
        return []
    if not base or not head or set(base) == {"0"}:
        return []
    result = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", "-z", base, head],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return [p.decode("utf-8") for p in result.stdout.split(b"\0") if p]


def self_test() -> None:
    impact_bundle = WORKFLOW_IMPACT_SETUP | WORKFLOW_IMPACT_FEATURE
    xone_bundle = WORKFLOW_XONE_SETUP | XONE_FEATURE_FILES
    and_bundle = WORKFLOW_AND_SETUP
    not_bundle = WORKFLOW_NOT_SETUP
    closed_bundle = SHACL_CLOSED_ACCEPTANCE_FILES
    node_kind_bundle = SHACL_NODE_KIND_ACCEPTANCE_FILES
    pattern_bundle = WORKFLOW_PATTERN_SETUP | PATTERN_FEATURE_FILES
    token_program_bundle = TOKEN_PROGRAM_MIGRATION_FILES
    external_checkpoint_bundle = EXTERNAL_CHECKPOINT_ACCEPTANCE
    external_mcp_gap_bundle = EXTERNAL_CHECKPOINT_MCP_GAP_SETUP
    external_mcp_tool_bundle = external_mcp_gap_bundle - {"workflow/secured_tests.py"}
    pattern_target = {"native": False, "browser": False, "wasi": False, "ode": False,
                      "migration_preview": False, "workflow_impact": False, "ontology_xone": False,
                      "ontology_pattern": True}
    or_bundle = OR_ONLY_ACCEPTANCE_FILES
    target_node_bundle = TARGET_NODE_ACCEPTANCE_FILES
    workflow_execution_focus_bundle = WORKFLOW_EXECUTION_FOCUS_SETUP
    workflow_execution_code_bundle = WORKFLOW_EXECUTION_FOCUS_CODE_SETUP
    error_boundary_bundle = ERROR_BOUNDARY_ACCEPTANCE_SETUP
    call_activity_standard_loop_bundle = CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE_SETUP
    call_activity_standard_loop_reference_bundle = CALL_ACTIVITY_STANDARD_LOOP_REFERENCE_ACCEPTANCE_SETUP
    choreography_event_target_bundle = CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE_SETUP
    cases = [
        (sorted(EXTERNAL_REACHABILITY_ACCEPTANCE), "pull_request",
         {"native": True, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": True}),
        (sorted(error_boundary_bundle), "pull_request", ERROR_BOUNDARY_ACCEPTANCE),
        (sorted(error_boundary_bundle - {"workflow/bpmn_execution_tests.cpp"}), "pull_request", ALL),
        (sorted(error_boundary_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(call_activity_standard_loop_bundle), "pull_request", CALL_ACTIVITY_STANDARD_LOOP_ACCEPTANCE),
        (sorted(call_activity_standard_loop_bundle - {"workflow/bpmn_execution_tests.cpp"}), "pull_request", ALL),
        (sorted(call_activity_standard_loop_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(call_activity_standard_loop_reference_bundle), "pull_request", WORKFLOW_EXECUTION_FOCUS_TARGET),
        (sorted(call_activity_standard_loop_reference_bundle), "push", ALL),
        (sorted(call_activity_standard_loop_reference_bundle - {"workflow/fixtures/execution/call-activity-standard-loop-unrolled.bpmn"}), "pull_request", ALL),
        (sorted(call_activity_standard_loop_reference_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(choreography_event_target_bundle), "pull_request", CHOREOGRAPHY_EVENT_TARGET_ACCEPTANCE),
        (sorted(choreography_event_target_bundle), "push", ALL),
        (sorted(choreography_event_target_bundle) + ["workflow/editor/choreography.js"], "pull_request", ALL),
        (sorted(choreography_event_target_bundle - {"workflow/editor/choreography.js"}), "pull_request", ALL),
        (sorted(choreography_event_target_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(workflow_execution_focus_bundle), "pull_request", WORKFLOW_EXECUTION_FOCUS_TARGET),
        (sorted(workflow_execution_code_bundle), "pull_request", WORKFLOW_EXECUTION_FOCUS_TARGET),
        (sorted(workflow_execution_code_bundle), "push", ALL),
        (sorted(workflow_execution_code_bundle), "workflow_run", ALL),
        (sorted(workflow_execution_code_bundle), "workflow_dispatch", ALL),
        (sorted(workflow_execution_code_bundle - {"workflow/bpmn_execution_tests.cpp"}), "pull_request", ALL),
        (sorted(workflow_execution_code_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(workflow_execution_code_bundle) + ["workflow/bpmn_execution_tests.cpp"], "pull_request", ALL),
        (sorted(workflow_execution_focus_bundle), "push", ALL),
        (sorted(workflow_execution_focus_bundle), "workflow_run", ALL),
        (sorted(workflow_execution_focus_bundle), "workflow_dispatch", ALL),
        (sorted(workflow_execution_focus_bundle - {"workflow/bpmn_execution_tests.cpp"}), "pull_request", ALL),
        (sorted(workflow_execution_focus_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(workflow_execution_focus_bundle) + ["workflow/bpmn_execution_tests.cpp"], "pull_request", ALL),
        (sorted(or_bundle), "pull_request", OR_ONLY_ACCEPTANCE_TARGET),
        (sorted(target_node_bundle), "pull_request", TARGET_NODE_ACCEPTANCE_TARGET),
        (sorted(TARGET_NODE_BASE_ACCEPTANCE_FILES), "pull_request", TARGET_NODE_ACCEPTANCE_TARGET),
        (sorted(target_node_bundle), "push", ALL),
        (sorted(target_node_bundle), "workflow_run", ALL),
        (sorted(target_node_bundle), "workflow_dispatch", ALL),
        (sorted(target_node_bundle - {"native-ontology-interchange.h"}), "pull_request", ALL),
        (sorted(target_node_bundle | {"unknown-target-node-file"}), "pull_request", ALL),
        (sorted(target_node_bundle) + ["ROADMAP.md"], "pull_request", ALL),
        (sorted(or_bundle), "push", ALL),
        (sorted(or_bundle), "workflow_run", ALL),
        (sorted(or_bundle), "workflow_dispatch", ALL),
        (sorted(or_bundle - {"ontology_interchange_tests.py"}), "pull_request", ALL),
        (sorted(or_bundle | {"unknown-or-file"}), "pull_request", ALL),
        (sorted(or_bundle) + ["ontology_interchange_tests.py"], "pull_request", ALL),
        (sorted(external_checkpoint_bundle), "pull_request",
         {"native": True, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": True}),
        (sorted(external_checkpoint_bundle), "push", ALL),
        (sorted(external_checkpoint_bundle - {"workflow/secured_tests.py"}), "pull_request", ALL),
        (sorted(token_program_bundle), "pull_request",
         {"native": False, "browser": False, "wasi": False, "ode": False,
          "migration_preview": True}),
        (sorted(token_program_bundle), "push", ALL),
        (sorted(token_program_bundle), "workflow_run", ALL),
        (sorted(token_program_bundle), "workflow_dispatch", ALL),
        (sorted(token_program_bundle - {"workflow/native_secured.inc"}), "pull_request", ALL),
        (sorted(token_program_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(token_program_bundle) + ["workflow/native_secured.inc"], "pull_request", ALL),
        (sorted(pattern_bundle), "pull_request", pattern_target),
        (sorted(pattern_bundle), "push", ALL),
        (sorted(pattern_bundle), "workflow_run", ALL),
        (sorted(pattern_bundle), "workflow_dispatch", ALL),
        (sorted(pattern_bundle - {"ontology_interchange_tests.py"}), "pull_request", ALL),
        (sorted(pattern_bundle | {"unknown-pattern-file"}), "pull_request", ALL),
        (sorted(pattern_bundle) + ["ontology_interchange_tests.py"], "pull_request", ALL),
        (
            sorted(CANDIDATE_DMN_ACCEPTANCE_FILES),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False, "workflow_candidate_dmn": True},
        ),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES), "push", ALL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES - {"workflow/publication_tests.py"}), "pull_request", ALL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(CANDIDATE_DMN_ACCEPTANCE_FILES) + ["workflow/native_secured.inc"], "pull_request", ALL),
        (
            sorted(FEEL_DECIMAL_MCP_ACCEPTANCE_FILES),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False,
             "workflow_candidate_dmn": True, "workflow_feel_decimal": True},
        ),
        (sorted(FEEL_DECIMAL_MCP_ACCEPTANCE_FILES), "push", ALL),
        (sorted(FEEL_DECIMAL_MCP_ACCEPTANCE_FILES - {"workflow/publication_tests.py"}), "pull_request", ALL),
        (sorted(FEEL_DECIMAL_MCP_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (
            sorted(FEEL_DECIMAL_ACCEPTANCE_FILES),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False, "workflow_feel_decimal": True},
        ),
        (
            sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False, "workflow_feel_decimal": True},
        ),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES), "push", ALL),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES - {"workflow/tests.cpp"}), "pull_request", ALL),
        (sorted(FEEL_DECIMAL_NEGATION_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "push", ALL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "workflow_run", ALL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES), "workflow_dispatch", ALL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES - {"workflow/tests.cpp"}), "pull_request", ALL),
        (sorted(FEEL_DECIMAL_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (
            sorted(ACTION_RETRY_ACCEPTANCE_FILES),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False},
        ),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "push", ALL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "workflow_run", ALL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES), "workflow_dispatch", ALL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES - {"workflow/action_tests.py"}), "pull_request", ALL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(ACTION_RETRY_ACCEPTANCE_FILES) + ["workflow/action_tests.py"], "pull_request", ALL),
        (
            sorted(TOKEN_BINDING_ACCEPTANCE_FILES),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False,
             "workflow_token_binding": True},
        ),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "push", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "workflow_run", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES), "workflow_dispatch", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES - {"workflow/token_journal_tests.py"}), "pull_request", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES - {"workflow/native_token_journal.inc"}), "pull_request", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(TOKEN_BINDING_ACCEPTANCE_FILES) + ["workflow/token_journal_tests.py"], "pull_request", ALL),
        (
            sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False},
        ),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "push", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "workflow_run", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES), "workflow_dispatch", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES - {"workflow/action_tests.py"}), "pull_request", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES - {"workflow/native_secured.inc"}), "pull_request", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(DECISION_EVIDENCE_ACCEPTANCE_FILES) + ["workflow/action_tests.py"], "pull_request", ALL),
        (
            sorted(ACTION_ACCEPTANCE_FILES),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": False},
        ),
        (sorted(ACTION_ACCEPTANCE_FILES), "push", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES), "workflow_run", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES), "workflow_dispatch", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES) + ["native-client-tests.py"], "pull_request", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES - {"interfaces/mcp/workflow-action-raft-test.mjs"}), "pull_request", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES | {"unrecognized-change.txt"}), "pull_request", ALL),
        (sorted(ACTION_ACCEPTANCE_FILES | {"ROADMAP.md"}), "pull_request", ALL),
        (sorted(xone_bundle), "pull_request",
         {"native": False, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": False, "ontology_xone": True}),
        (sorted(xone_bundle), "push", ALL),
        (sorted(xone_bundle), "workflow_run", ALL),
        (sorted(xone_bundle), "workflow_dispatch", ALL),
        (sorted(xone_bundle - {"native-ontology-interchange.h"}), "pull_request", ALL),
        (sorted(xone_bundle | {"unexpected-change.txt"}), "pull_request", ALL),
        (sorted(xone_bundle) + ["native-ontology-interchange.h"], "pull_request", ALL),
        (sorted(closed_bundle), "pull_request", OR_ONLY_ACCEPTANCE_TARGET),
        (sorted(closed_bundle), "push", ALL),
        (sorted(closed_bundle - {"native-ontology-assertion-import.h"}), "pull_request",
         {"native": False, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": False, "ontology_xone": True}),
        (sorted(closed_bundle - {"native-ontology-graph-write.h"}), "pull_request", ALL),
        (sorted(closed_bundle | {"unknown-closed-file"}), "pull_request", ALL),
        (sorted(node_kind_bundle), "pull_request", OR_ONLY_ACCEPTANCE_TARGET),
        (sorted(node_kind_bundle), "push", ALL),
        (sorted(node_kind_bundle - {"native-ontology-interchange.h"}), "pull_request", ALL),
        (sorted(node_kind_bundle | {"unknown-node-kind-file"}), "pull_request", ALL),
        (sorted(not_bundle), "pull_request",
         {"native": False, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": False, "ontology_xone": True}),
        (sorted(not_bundle), "push", ALL),
        (sorted(not_bundle), "workflow_run", ALL),
        (sorted(not_bundle - {"ontology_interchange_tests.py"}), "pull_request", ALL),
        (sorted(not_bundle | {"native-ontology-assertions.h"}), "pull_request", ALL),
        (sorted(not_bundle | {"workflow/native_impact.inc"}), "pull_request", ALL),
        (sorted(not_bundle) + ["ROADMAP.md"], "pull_request", ALL),
        (sorted(and_bundle), "pull_request", OR_ONLY_ACCEPTANCE_TARGET),
        (sorted(and_bundle), "push", ALL),
        (sorted(and_bundle), "workflow_run", ALL),
        (sorted(and_bundle), "workflow_dispatch", ALL),
        (sorted(and_bundle - {"native-ontology-interchange.h"}), "pull_request", ALL),
        (sorted(and_bundle | {"unknown-and-file"}), "pull_request", ALL),
        (sorted(and_bundle) + ["native-ontology-interchange.h"], "pull_request", ALL),
        (
            sorted(EXTERNAL_CHECKPOINT_TEST_SETUP),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": True},
        ),
        (sorted(EXTERNAL_CHECKPOINT_TEST_SETUP), "push", ALL),
        (sorted(EXTERNAL_CHECKPOINT_TEST_SETUP - {"workflow/secured_tests.py"}),
         "pull_request", ALL),
        (sorted(EXTERNAL_CHECKPOINT_TEST_SETUP | {"workflow/native_impact.inc"}),
         "pull_request", ALL),
        (sorted(external_mcp_gap_bundle), "pull_request",
         {"native": True, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": True}),
        (sorted(external_mcp_tool_bundle), "pull_request",
         {"native": True, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": True}),
        (sorted(external_mcp_gap_bundle), "push", ALL),
        (sorted(external_mcp_gap_bundle - {"interfaces/mcp/workflow-state-raft-test.mjs"}),
         "pull_request", ALL),
        (sorted(external_mcp_gap_bundle | {"workflow/native_impact.inc"}),
         "pull_request", ALL),
        (
            sorted(impact_bundle),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": True},
        ),
        (
            sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE),
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": False,
             "migration_preview": False, "workflow_impact": True},
        ),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE), "pull_request",
         {"native": True, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": True}),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(WORKFLOW_OPERATION_IMPACT_MCP_ACCEPTANCE - {"native-client-tests.py"}), "pull_request", ALL),
        (sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(WORKFLOW_OPERATION_IMPACT_ACCEPTANCE - {"workflow/native_impact.inc"}), "pull_request", ALL),
        (sorted(impact_bundle), "push", ALL),
        (sorted(impact_bundle), "workflow_run", ALL),
        (sorted(impact_bundle), "workflow_dispatch", ALL),
        (sorted(impact_bundle - {"workflow/native_impact.inc"}), "pull_request", ALL),
        (sorted(impact_bundle | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(impact_bundle) + ["workflow/native_impact.inc"], "pull_request", ALL),
        (
            sorted(MIGRATION_MAPPING_FEATURE),
            "pull_request",
            {"native": False, "browser": False, "wasi": True, "ode": False,
             "migration_preview": True, "workflow_migration_map": True},
        ),
        (
            sorted(MIGRATION_MAPPING_SETUP),
            "pull_request",
            {"native": False, "browser": False, "wasi": True, "ode": False,
             "migration_preview": True, "workflow_migration_map": True},
        ),
        (
            sorted(MIGRATION_MAPPING_SETUP | {"workflow/other-change.cpp"}),
            "pull_request",
            ALL,
        ),
        (
            sorted(MIGRATION_MAPPING_SETUP - {".github/workflows/pages.yml"}),
            "pull_request",
            ALL,
        ),
        (
            sorted(MIGRATION_MAPPING_SETUP) + [".github/workflows/pages.yml"],
            "pull_request",
            ALL,
        ),
        (sorted(MIGRATION_MAPPING_SETUP), "push", ALL),
        (sorted(MIGRATION_MAPPING_SETUP), "workflow_run", ALL),
        (sorted(MIGRATION_MAPPING_SETUP), "workflow_dispatch", ALL),
        (
            ["workflow/editor/MODELING-COVERAGE.md", "workflow/editor/editor.test.cjs"],
            "pull_request",
            {"native": False, "browser": True, "wasi": False, "ode": False,
             "migration_preview": False},
        ),
        (
            ["workflow/migration-preview/acceptance.py"],
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": True},
        ),
        (
            ["workflow/migration-preview/acceptance.py"],
            "push",
            ALL,
        ),
        (
            sorted(MCP_MIGRATION_IDEMPOTENCY_FILES),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": True},
        ),
        (sorted(MCP_MIGRATION_IDEMPOTENCY_FILES), "push", ALL),
        (sorted(MCP_MIGRATION_IDEMPOTENCY_FILES - {"workflow/migration-preview/acceptance.py"}),
         "pull_request", ALL),
        (sorted(MCP_MIGRATION_IDEMPOTENCY_FILES | {"interfaces/mcp/server.mjs"}),
         "pull_request", ALL),
        (
            sorted(MIGRATION_PREVIEW_SETUP),
            "pull_request",
            {"native": False, "browser": False, "wasi": False, "ode": False,
             "migration_preview": True},
        ),
        (
            sorted(MIGRATION_PREVIEW_SETUP),
            "push",
            ALL,
        ),
        (
            sorted(MIGRATION_PREVIEW_SETUP - {".github/scripts/ontology_ci_paths.py"}),
            "pull_request",
            ALL,
        ),
        (
            sorted(MIGRATION_PREVIEW_SETUP | {"workflow/unknown.cpp"}),
            "pull_request",
            ALL,
        ),
        (
            ["workflow/migration-preview/acceptance.py", "workflow/editor/editor.test.cjs"],
            "pull_request",
            ALL,
        ),
        (
            sorted(MIGRATION_PREVIEW_SETUP | {"workflow/other-change.cpp"}),
            "pull_request",
            ALL,
        ),
        (
            ["workflow/bpmn_bpel.cpp", "workflow/bpel-check/verify.py"],
            "pull_request",
            {"native": True, "browser": False, "wasi": False, "ode": True,
             "migration_preview": False},
        ),
        (
            ["workflow/fixtures/execution/call-activity.json"],
            "pull_request",
            {"native": True, "browser": True, "wasi": False, "ode": False,
             "migration_preview": False},
        ),
        (
            ["workflow/extension_tests.cpp"],
            "pull_request",
            {"native": True, "browser": True, "wasi": True, "ode": False,
             "migration_preview": False},
        ),
        (
            ["workflow/choreography_message_tests.cpp"],
            "pull_request",
            {"native": True, "browser": False, "wasi": True, "ode": False,
             "migration_preview": False},
        ),
        (
            ["workflow/bpmn_message.hpp"],
            "pull_request",
            {"native": True, "browser": False, "wasi": True, "ode": True,
             "migration_preview": False},
        ),
        (
            ["workflow/bpmn_execution.cpp", "workflow/editor/editor.test.cjs"],
            "pull_request",
            ALL,
        ),
        (
            ["workflow/editor/editor.test.cjs", "workflow/bpmn_bpel.cpp"],
            "pull_request",
            ALL,
        ),
        ([".github/workflows/workflow-engine.yml"], "pull_request", ALL),
        (["native-unexpected.h"], "pull_request", ALL),
        (["native-ontology-impact.h"], "pull_request", ALL),
        (["native-ontology-graph-write.h"], "pull_request", ALL),
        (["native-ontology-interchange.h"], "pull_request", ALL),
        (["native-ontology-validation.h"], "pull_request", ALL),
        (["workflow/editor/editor.test.cjs"], "workflow_dispatch", ALL),
        ([], "pull_request", ALL),
    ]
    cases.extend([
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES), "pull_request",
         {"native": False, "browser": False, "wasi": False, "ode": False,
          "migration_preview": False, "workflow_impact": False, "workflow_token_binding": True}),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES), "push", ALL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES - {"workflow/token_journal_tests.py"}), "pull_request", ALL),
        (sorted(TOKEN_INPUT_ACCEPTANCE_FILES | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP), "pull_request", WORKFLOW_DRAFT_VALIDATION_TARGET),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP), "push", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_TEST_SETUP | {"workflow/unrelated.cpp"}), "pull_request", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP), "pull_request", WORKFLOW_DRAFT_VALIDATION_TARGET),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP), "push", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP), "workflow_run", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP - {"workflow/publication_tests.py"}), "pull_request", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP | {"unknown-draft-file"}), "pull_request", ALL),
        (sorted(SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP), "pull_request", SYNTRIQ_PUBLISH_ACCEPTANCE_TARGET),
        (sorted(SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP), "push", ALL),
        (sorted(SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP - {"workflow/editor/syntriq-adapter.test.mjs"}), "pull_request", ALL),
        (sorted(SYNTRIQ_PUBLISH_ACCEPTANCE_SETUP | {"workflow/editor/unrelated.mjs"}), "pull_request", ALL),
        (sorted(WORKFLOW_DRAFT_VALIDATION_SETUP) + ["workflow/publication_tests.py"], "pull_request", ALL),
        (sorted(RULE_VERSION_SETUP), "pull_request", RULE_VERSION_TARGET),
        (sorted(RULE_VERSION_SETUP), "push", ALL),
        (sorted(RULE_VERSION_SETUP), "workflow_run", ALL),
        (sorted(RULE_VERSION_SETUP - {"ontology_reasoning_tests.py"}), "pull_request", ALL),
        (sorted(RULE_VERSION_SETUP | {"unknown-rule-file"}), "pull_request", ALL),
    ])
    cases.extend([
        (sorted(CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES), "pull_request", CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE),
        (sorted(CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES), "push", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES - {"workflow/editor/editor.test.cjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_SPLIT_ACCEPTANCE_FILES | {"workflow/editor/unrelated.mjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP), "pull_request", CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE),
        (sorted(CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP), "push", ALL),
        (sorted(CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP - {"workflow/editor/editor.test.cjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_CONDITIONAL_EVENT_VISIBILITY_ACCEPTANCE_SETUP | {"workflow/editor/unrelated.mjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP), "pull_request", CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE),
        (sorted(CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP), "push", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP - {"workflow/editor/editor.test.cjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP - {"workflow/editor/fixtures/choreography-inclusive-nested-visibility.bpmn"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_INCLUSIVE_VISIBILITY_ACCEPTANCE_SETUP | {"workflow/editor/unrelated.mjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP), "pull_request", CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE),
        (sorted(CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP), "push", ALL),
        (sorted(CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP - {"workflow/editor/editor.test.cjs"}), "pull_request", ALL),
        (sorted(CHOREOGRAPHY_BOUNDARY_TIMER_ACCEPTANCE_SETUP | {"workflow/editor/unrelated.mjs"}), "pull_request", ALL),
    ])
    for paths, event, expected in cases:
        actual = route(paths, event)
        if actual != expected:
            raise AssertionError(f"{event} {paths}: expected {expected}, got {actual}")


def main() -> int:
    if "--self-test" in sys.argv:
        self_test()
        print("Workflow CI path routing self-test passed.")
        return 0

    event = os.environ.get("GITHUB_EVENT_NAME", "")
    base = os.environ.get("BASE_SHA", "")
    head = os.environ.get("HEAD_SHA", "")
    try:
        paths = changed_paths(event, base, head)
    except Exception as exc:  # Fail open: execute every test target if diff lookup fails.
        print(f"Path classification failed; selecting full matrix: {exc}", file=sys.stderr)
        paths = []

    selected = route(paths, event)
    selected.setdefault("workflow_impact", False)
    selected.setdefault("ontology_xone", False)
    selected.setdefault("ontology_rule_version", False)
    selected.setdefault("ontology_pattern", False)
    selected.setdefault("workflow_migration_map", False)
    selected.setdefault("workflow_token_binding", False)
    selected.setdefault("syntriq_publish_acceptance", False)
    selected.setdefault("workflow_execution_focus", False)
    selected.setdefault("workflow_document_focus", False)
    selected.setdefault("workflow_candidate_dmn", False)
    print(f"Changed paths: {paths}", file=sys.stderr)
    print(f"Selected jobs: {selected}", file=sys.stderr)
    output = os.environ.get("GITHUB_OUTPUT")
    lines = [f"{key}={'true' if value else 'false'}" for key, value in selected.items()]
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            stream.write("\n".join(lines) + "\n")
    else:
        print("\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

