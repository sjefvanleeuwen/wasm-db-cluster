#!/usr/bin/env python3
"""Fail-closed proof for reusing exact pull-request Workflow Engine checks on push."""
from __future__ import annotations

import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request


JOB_NAMES = {
    "native": ("native", "native-tests"),
    "browser": ("browser-wasm", "browser-wasm-tests"),
    "wasi": ("wasi-wasmer", "wasi-wasmer-tests"),
}


def truth(value: object) -> bool:
    return value is True or str(value).lower() == "true"


def successful_job(jobs: list[dict], name: str) -> dict | None:
    matches = [job for job in jobs if job.get("name") == name]
    if len(matches) != 1 or matches[0].get("conclusion") != "success":
        return None
    return matches[0]


def verify_ode_step(job: dict) -> bool:
    steps = job.get("steps")
    if not isinstance(steps, list):
        return False
    matches = [
        step for step in steps
        if step.get("name") == "Compare mapped BPMN traces with Apache ODE"
    ]
    return len(matches) == 1 and matches[0].get("conclusion") == "success"


def assess(
    *,
    event: str,
    push_sha: str,
    push_commit: dict | None,
    associated_prs: list[dict] | None,
    pr_head_commit: dict | None,
    runs: list[dict] | None,
    jobs_by_run: dict[int, list[dict]] | None,
    run_details_by_id: dict[int, dict] | None,
    workflow_id: int | None,
    selected: dict[str, bool],
) -> dict[str, bool]:
    """Return reusable targets only when identity, ancestry, and exact checks agree."""
    empty = {key: False for key in ("native", "browser", "wasi", "ode")}
    if event != "push":
        return empty
    if not isinstance(push_commit, dict) or not isinstance(associated_prs, list):
        return empty
    if len(associated_prs) != 1:
        return empty

    pr = associated_prs[0]
    parents = push_commit.get("parents")
    push_tree = (push_commit.get("commit") or {}).get("tree", {}).get("sha")
    pr_base = (pr.get("base") or {}).get("sha")
    pr_head_sha = (pr.get("head") or {}).get("sha")
    pr_head_tree = (pr_head_commit or {}).get("commit", {}).get("tree", {}).get("sha")
    if (
        pr.get("state") != "closed"
        or not pr.get("merged_at")
        or pr.get("merge_commit_sha") != push_sha
        or not isinstance(parents, list)
        or len(parents) != 1
        or parents[0].get("sha") != pr_base
        or not push_tree
        or push_tree != pr_head_tree
        or not pr_head_sha
    ):
        return empty

    if (
        not isinstance(runs, list)
        or not isinstance(jobs_by_run, dict)
        or not isinstance(run_details_by_id, dict)
    ):
        return empty
    matching_runs = [
        run for run in runs
        if run.get("event") == "pull_request"
        and run.get("workflow_id") == workflow_id
        and run.get("head_sha") == pr_head_sha
    ]
    if not matching_runs:
        return empty
    matching_runs.sort(key=lambda run: run.get("created_at", ""), reverse=True)
    run = matching_runs[0]
    if run.get("status") != "completed" or run.get("conclusion") != "success":
        return empty
    # List-runs responses can omit pull_requests even when run details contain it.
    # Fetch the exact selected run and bind its identity to the squash-associated PR.
    run_id = run.get("id")
    if not isinstance(run_id, int):
        return empty
    detail = run_details_by_id.get(run_id)
    if not isinstance(detail, dict):
        return empty
    identity_fields = ("id", "event", "workflow_id", "head_sha", "head_branch", "status", "conclusion")
    if any(detail.get(field) != run.get(field) for field in identity_fields):
        return empty
    if detail.get("status") != "completed" or detail.get("conclusion") != "success":
        return empty
    tested_tree = (detail.get("head_commit") or {}).get("tree_id")
    if not tested_tree or tested_tree != pr_head_tree:
        return empty
    # Some GitHub Actions run and check-suite responses omit pull_requests
    # altogether. The push commit's own PR association above is authoritative;
    # when run metadata is present, require it to agree. When absent, bind this
    # run to the same PR head branch and SHA, and still require each selected job
    # to have actually succeeded below.
    run_prs = detail.get("pull_requests")
    if run_prs is not None:
        if not isinstance(run_prs, list):
            return empty
        if run_prs:
            if len(run_prs) != 1:
                return empty
            run_pr = run_prs[0]
            if (
                run_pr.get("number") != pr.get("number")
                or (run_pr.get("base") or {}).get("sha") != pr_base
                or (run_pr.get("head") or {}).get("sha") != pr_head_sha
            ):
                return empty
    if (
        detail.get("head_sha") != pr_head_sha
        or detail.get("head_branch") != (pr.get("head") or {}).get("ref")
    ):
        return empty
    jobs = jobs_by_run.get(run_id)
    if not isinstance(jobs, list) or successful_job(jobs, "Verify selected workflow targets") is None:
        return empty

    for target, (wrapper_name, test_name) in JOB_NAMES.items():
        if truth(selected.get(target)):
            if successful_job(jobs, wrapper_name) is None:
                return empty
            if successful_job(jobs, test_name) is None:
                return empty
    if truth(selected.get("ode")):
        native_test = successful_job(jobs, JOB_NAMES["native"][1])
        if native_test is None or not verify_ode_step(native_test):
            return empty

    return {key: truth(selected.get(key)) for key in empty}


def api_get(url: str, token: str) -> dict | list:
    request = urllib.request.Request(
        url,
        headers={
            "Accept": "application/vnd.github+json",
            "Authorization": f"Bearer {token}",
            "X-GitHub-Api-Version": "2022-11-28",
        },
    )
    with urllib.request.urlopen(request, timeout=15) as response:
        payload = json.loads(response.read().decode("utf-8"))
    return payload


def page(url: str, token: str) -> list[dict] | None:
    payload = api_get(url + ("&" if "?" in url else "?") + "per_page=100&page=1", token)
    if not isinstance(payload, list) or len(payload) >= 100:
        return None
    return payload


def live_proof() -> dict[str, bool]:
    selected = {
        key: truth(os.environ.get(key.upper(), "false"))
        for key in ("native", "browser", "wasi", "ode")
    }
    empty = {key: False for key in selected}
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    if event != "push":
        return empty

    token = os.environ.get("GH_TOKEN", "")
    repo = os.environ.get("GITHUB_REPOSITORY", "")
    push_sha = os.environ.get("HEAD_SHA", "")
    if not token or not repo or len(push_sha) != 40:
        return empty
    api = "https://api.github.com/repos/" + repo
    try:
        prs = page(f"{api}/commits/{push_sha}/pulls", token)
        if prs is None:
            return empty
        associated = [
            pr for pr in prs
            if pr.get("state") == "closed"
            and pr.get("merged_at")
            and pr.get("merge_commit_sha") == push_sha
        ]
        if len(associated) != 1:
            return empty
        pr = associated[0]
        commit = api_get(f"{api}/commits/{push_sha}", token)
        head_sha = (pr.get("head") or {}).get("sha", "")
        if len(head_sha) != 40:
            return empty
        pr_head_commit = api_get(f"{api}/commits/{head_sha}", token)
        workflow = api_get(f"{api}/actions/workflows/workflow-engine.yml", token)
        workflow_id = workflow.get("id") if isinstance(workflow, dict) else None
        if not isinstance(workflow_id, int):
            return empty
        run_data = api_get(
            f"{api}/actions/runs?head_sha={urllib.parse.quote(head_sha)}"
            f"&event=pull_request&per_page=100&page=1",
            token,
        )
        if not isinstance(run_data, dict) or run_data.get("total_count", 0) >= 100:
            return empty
        runs = run_data.get("workflow_runs")
        if not isinstance(runs, list):
            return empty
        matching = [
            run for run in runs
            if run.get("workflow_id") == workflow_id
            and run.get("event") == "pull_request"
            and run.get("head_sha") == head_sha
        ]
        if not matching:
            return empty
        matching.sort(key=lambda run: run.get("created_at", ""), reverse=True)
        run_id = matching[0].get("id")
        if not isinstance(run_id, int):
            return empty
        run_detail = api_get(f"{api}/actions/runs/{run_id}", token)
        if not isinstance(run_detail, dict) or run_detail.get("id") != run_id:
            return empty
        jobs_data = api_get(
            f"{api}/actions/runs/{run_id}/jobs?per_page=100&page=1", token
        )
        if not isinstance(jobs_data, dict) or jobs_data.get("total_count", 0) >= 100:
            return empty
        jobs = jobs_data.get("jobs")
        if not isinstance(jobs, list):
            return empty
        result = assess(
            event=event,
            push_sha=push_sha,
            push_commit=commit,
            associated_prs=associated,
            pr_head_commit=pr_head_commit,
            runs=runs,
            jobs_by_run={run_id: jobs},
            run_details_by_id={run_id: run_detail},
            workflow_id=workflow_id,
            selected=selected,
        )
        return result
    except (urllib.error.URLError, TimeoutError, ValueError, KeyError, TypeError) as exc:
        print(f"Post-merge reuse proof unavailable; running selected matrix: {exc}", file=sys.stderr)
        return empty


def fixture_jobs(*, failed: str | None = None, ode: bool = True) -> list[dict]:
    def job(name: str, steps: list[dict] | None = None) -> dict:
        return {"name": name, "conclusion": "failure" if name == failed else "success", "steps": steps or []}
    native_steps = [
        {"name": "Compare mapped BPMN traces with Apache ODE", "conclusion": "success" if ode else "failure"}
    ]
    return [
        job("native", native_steps),
        job("native-tests", native_steps),
        job("browser-wasm"),
        job("browser-wasm-tests"),
        job("wasi-wasmer"),
        job("wasi-wasmer-tests"),
        job("Verify selected workflow targets"),
    ]


def self_test() -> None:
    selected = {"native": True, "browser": True, "wasi": False, "ode": True}
    sha = "a" * 40
    base = "b" * 40
    head = "c" * 40
    tree = "d" * 40
    push = {"parents": [{"sha": base}], "commit": {"tree": {"sha": tree}}}
    pr = {
        "state": "closed",
        "merged_at": "2026-01-01T00:00:00Z",
        "merge_commit_sha": sha,
        "base": {"sha": base},
        "head": {"sha": head, "ref": "feature"},
    }
    pr_head = {"commit": {"tree": {"sha": tree}}}
    # The run summary intentionally has no PR association; the squash commit's
    # merged-PR association below supplies exact base/head provenance.
    run = {
        "id": 7,
        "event": "pull_request",
        "workflow_id": 9,
        "head_sha": head,
        "head_branch": "feature",
        "status": "completed",
        "conclusion": "success",
        "created_at": "2026-01-01T00:00:00Z",
    }
    # This fixture mirrors the repository's actual API response: run and
    # check-suite PR associations are empty, but the merge commit identifies the
    # exact merged PR and the selected run's branch/SHA/tree match its head.
    run_detail = {
        **run,
        "head_commit": {"tree_id": tree},
        "pull_requests": [],
    }
    pr = {**pr, "number": 123}
    good_jobs = fixture_jobs()
    good = assess(
        event="push", push_sha=sha, push_commit=push, associated_prs=[pr],
        pr_head_commit=pr_head, runs=[run], jobs_by_run={7: good_jobs},
        run_details_by_id={7: run_detail}, workflow_id=9, selected=selected,
    )
    assert good == selected, f"squash merge exact-match fixture failed: {good}"

    cases = [
        ("manual dispatch", {"event": "workflow_dispatch"}),
        ("pull request", {"event": "pull_request"}),
        ("base drift", {"push_commit": {**push, "parents": [{"sha": "e" * 40}]}}),
        ("tree mismatch", {"pr_head_commit": {"commit": {"tree": {"sha": "f" * 40}}}}),
        ("missing PR", {"associated_prs": []}),
        ("missing exact check", {"runs": []}),
        ("missing run detail", {"run_details_by_id": {}}),
        ("detail identity mismatch", {"run_details_by_id": {7: {**run_detail, "head_sha": "e" * 40}}}),
        ("detail branch mismatch", {"run_details_by_id": {7: {**run_detail, "head_branch": "other-branch"}}}),
        ("detail tree mismatch", {"run_details_by_id": {7: {**run_detail, "head_commit": {"tree_id": "f" * 40}}}}),
        ("empty push PR response", {"associated_prs": []}),
        ("multiple merged PR associations", {"associated_prs": [pr, {**pr, "number": 124}]}),
        ("push PR merge SHA mismatch", {"associated_prs": [{**pr, "merge_commit_sha": "e" * 40}]}),
        (
            "run association head mismatch",
            {"run_details_by_id": {7: {**run_detail, "pull_requests": [{"number": 123, "base": {"sha": base}, "head": {"sha": "e" * 40}}]}}},
        ),
        (
            "tested base mismatch",
            {"run_details_by_id": {7: {**run_detail, "pull_requests": [{"number": 123, "base": {"sha": "e" * 40}, "head": {"sha": head}}]}}},
        ),
        (
            "missing required verifier",
            {"jobs_by_run": {7: [job for job in good_jobs if job.get("name") != "Verify selected workflow targets"]}},
        ),
        ("failed selected job", {"jobs_by_run": {7: fixture_jobs(failed="native-tests")}}),
        ("failed ODE comparison", {"jobs_by_run": {7: fixture_jobs(ode=False)}}),
    ]
    baseline = dict(
        event="push", push_sha=sha, push_commit=push, associated_prs=[pr],
        pr_head_commit=pr_head, runs=[run], jobs_by_run={7: good_jobs},
        run_details_by_id={7: run_detail}, workflow_id=9, selected=selected,
    )
    for name, changes in cases:
        args = {**baseline, **changes}
        actual = assess(**args)
        assert not any(actual.values()), f"{name} must fail closed, got {actual}"


def main() -> None:
    if "--self-test" in sys.argv:
        self_test()
        print("Workflow post-merge reuse proof self-test passed.")
        return
    result = live_proof()
    output = os.environ.get("GITHUB_OUTPUT")
    lines = [f"{key}={'true' if value else 'false'}" for key, value in result.items()]
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            stream.write("\n".join(lines) + "\n")
    else:
        print("\n".join(lines))


if __name__ == "__main__":
    main()
