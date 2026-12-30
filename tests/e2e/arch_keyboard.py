"""Audit UI-07 keyboard navigation and audio device feedback in English and Simplified Chinese."""

from arch_ui import main


if __name__ == "__main__":
    report = main(__doc__, "keyboard", ("en", "zh_CN"))
    # Preserve observations from both locales before failing the audit on any discrepancy.
    failures = [f"{language}/{name}" for language, trial in report["trials"].items()
                for name, passed in trial["checks"].items() if not passed]
    if failures:
        raise SystemExit("Keyboard and feedback checks failed: " + ", ".join(failures))
