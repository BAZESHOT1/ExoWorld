# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent ROCKS) - quick rebuild of /Game/Rocks/Materials/M_RockHighlight only.

Same graph as Scripts/rocks/import_rocks.py::build_highlight_material (the constants live there); this wrapper
only touches the highlight material so colour/opacity can be tuned without re-importing meshes or textures.

Run headless:
    .\\Scripts\\vegetation\\run_ue_python.ps1 -Script Scripts\\rocks\\update_highlight_material.py -LogName rocks_highlight
"""
from __future__ import annotations

import sys
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import import_rocks as R  # noqa: E402


def main():
    try:
        R.EAL.make_directory(R.MAT_DIR)
        R.build_highlight_material()
        R.REPORT["ok"] = len(R.ERRORS) == 0
        summary = {"errors": len(R.ERRORS), "emissive": list(R.HIGHLIGHT_EMISSIVE), "opacity": R.HIGHLIGHT_OPACITY}
        (R.SRC_ROOT / "highlight_report.json").write_text(__import__("json").dumps({"summary": summary, "materials": R.REPORT["materials"]}, indent=1), encoding="utf-8")
        R.log(f"=== highlight material update done: {summary} ===")
    except Exception as exc:  # noqa: BLE001
        R.error(f"highlight update failed: {exc}\n{traceback.format_exc()}")


if __name__ == "__main__":
    main()
