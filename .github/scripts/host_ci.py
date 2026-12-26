"""Partition host discovery without dropping new tests or import failures."""
import os
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
REPLAYS = {
    "test_aquarium_mic_lvgl.AquariumMicLvgl.test_touch_and_visit_lifecycle",
    "test_aquarium_mic_lvgl.AquariumMicLvgl.test_checkpoint_channel_is_bounded_and_never_retries",
    "test_aquarium_mic_lvgl.AquariumMicLvgl.test_lua_and_native_production_draw_capture",
    "test_dual_script_host.DualScriptHost.test_real_engines_and_shared_host",
    "test_aquarium_lease.AquariumLease.test_production_lease_and_target_accounting_gate",
    "test_scene2d_runtime.Scene2DRuntimeTest.test_car_demo_and_aquarium_hybrid_runtime",
    "test_aquarium_startup.CheckpointStartup.test_reduced_budget_and_stage_witness",
    "test_aquarium_scene_slice.AquariumSceneSlice.test_scene_replay_and_runtime_costs",
}


def docs_only(paths):
    return bool(paths) and all(
        path.startswith(b"docs/") and path.endswith(b".md")
        and not path.endswith(b"/AGENTS.md") and b"\n" not in path
        for path in paths
    )


def docs_pr():
    if os.environ.get("GITHUB_EVENT_NAME") != "pull_request":
        return False
    # Include deletions and both sides of renames. Reject symlinks and mode changes.
    diff = subprocess.check_output([
        "git", "diff", "--raw", "-z", "--no-renames",
        os.environ["BASE_SHA"] + "..." + os.environ["HEAD_SHA"], "--",
    ])
    fields = diff.split(b"\0")[:-1]
    for header in fields[::2]:
        old, new = header[1:].split()[:2]
        if {old, new} - {b"000000", b"100644"}:
            return False
    return docs_only(fields[1::2])


def cases(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from cases(item)
        else:
            yield item


def run(group):
    loader = unittest.TestLoader()
    directory = ROOT / "tools/tests"
    if group in ("docs-direct", "native"):
        # Mixed modules still run their non-native tests in the direct pass.
        sys.path.insert(0, str(directory))
        modules = sorted({name.split(".")[0] for name in REPLAYS})
        suite = loader.loadTestsFromNames(modules)
    else:
        suite = loader.discover(str(directory))
    selected = unittest.TestSuite(
        case for case in cases(suite)
        if (case.id() in REPLAYS) == (group == "native")
    )
    if not selected.countTestCases():
        raise SystemExit("empty host shard")
    return unittest.TextTestRunner().run(selected).wasSuccessful()


if __name__ == "__main__":
    if sys.argv[1:] == ["scope"]:
        print("docs=" + str(docs_pr()).lower())
    elif sys.argv[1:] in (["native"], ["remaining"], ["docs-direct"]):
        sys.exit(not run(sys.argv[1]))
    else:
        raise SystemExit("expected scope, native, remaining or docs-direct")
