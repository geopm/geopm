To get started with rust, install the toolchain via rustup.  More info can be found here: https://rustup.rs/

geopmd-proxy requires Rust 1.88 or later (`rust-version` in `Cargo.toml`).
Older distribution toolchains, such as the default `rustc` 1.75 on Ubuntu
24.04, cannot build it; use rustup or a newer packaged toolchain.

`build.sh` also requires cargo-deb.  Install it via:
```
cargo install cargo-deb
```

Dependency versions are pinned in `Cargo.lock`, and `build.sh` builds with
`--locked`.  CI runs these checks, which require cargo-deny
(https://github.com/EmbarkStudios/cargo-deny):
```
cargo vendor --locked
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked --all-targets
cargo deny --locked check advisories licenses bans sources
```

# geopmdrs

Directory contains the implementation for the geopmd gRPC UDS proxy server.  This
proxy server is required to work around the lack of support for UDS credentials
in the C++/Python implementation for grpc:

https://github.com/grpc/grpc/issues/28755

The work-around that we are using for this problem is to create a proxy grpc
server in Rust where UDS credentials are supported. The proxy server runs on an
open permissions UDS file, and then forwards the credentials with the
request/result to/from a root only r/w UDS file monitored by the real geopmd
service process (written in python).
