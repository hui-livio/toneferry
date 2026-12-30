"""Check LINUX-01 fixed output selection and routing on the verified Arch desktop."""

from arch_ui import main


if __name__ == "__main__":
    main(__doc__, "output", ("fixed", "retry", "missing_device", "missing_device_with_file",
                            "duplicate_mode", "duplicate_mode_with_file"))
