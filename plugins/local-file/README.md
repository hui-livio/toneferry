# Official local-file Provider

The production Provider package will be added here after the S0 QuickJS-NG
runtime and signed-package loading gates are frozen. The Provider may use only
`host.localMedia`, `host.storage`, and `host.logger`; it must never receive a
filesystem path, file descriptor, or media bytes.
