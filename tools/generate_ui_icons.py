#!/usr/bin/env python3
"""Compatibility entry point for the 2.x product asset generator."""

if __package__:
    from .legacy.generate_ui_icons import ASSETS, generate, main, png, render_alpha4, vector_contours
else:
    import sys
    from pathlib import Path

    # Isolated Python and safe-path mode omit the script directory.
    tools_dir = str(Path(__file__).resolve().parent)
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    from legacy.generate_ui_icons import ASSETS, generate, main, png, render_alpha4, vector_contours


if __name__ == "__main__":
    main()
