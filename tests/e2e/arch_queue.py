"""Run the QUEUE-01 desktop interactions on one verified Arch download in two clean sessions."""

from arch_ui import main


if __name__ == "__main__":
    main(__doc__, "queue", ("quit", "kill"))
