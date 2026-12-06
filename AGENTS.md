# Repository Guidelines

## Project Structure & Module Organization

- `firmware/main/` starts the ESP32-S3 application. `firmware/components/` contains board drivers and the UI, networking, plugin, and CLI server modules. Asset generators live in `firmware/tools/`.
- `cli/src/` contains the Rust companion CLI. Put command handlers in `cli/src/commands/`, USB, Wi-Fi, and BLE implementations in `cli/src/transport/`, and integration tests in `cli/tests/`.
- `plugins/desktop1_weather/` and `plugins/desktop2_agent/` contain desktop manifests, layouts, or assets. Packaged `.n4p` files live in `plugins/dist/`, browser prototypes in `prototype/`, and screenshots in `docs/images/`.

## Build, Test, and Development Commands

- Firmware uses ESP-IDF v5.5. Activate the toolchain with `source env.sh` from the root when using `tools/esp-idf`. In `firmware/`, initialize a fresh build with `idf.py set-target esp32s3`, then run `idf.py build`. Use `idf.py -p PORT flash monitor` to flash and monitor a connected board.
- From `cli/`, use stable Rust and run `cargo build --release --locked` for the release binary or `cargo run --locked -- --help` to try the CLI locally. If rustup has no default, select an installed toolchain with `cargo +TOOLCHAIN`.
- From the root, pack a desktop with `python3 plugins/tools/pack_plugin.py plugins/desktop1_weather plugins/dist/desktop1_weather.n4p`. Validate it offline with `cli/target/release/code-buddy desktop inspect plugins/dist/desktop1_weather.n4p`.
- Run `python3 scripts/release.py check` to verify version consistency against root `VERSION`.

## Coding Style & Naming Conventions

Use four-space indentation for Rust and project C++. Format changed Rust code with `rustfmt` and use `snake_case` for Rust modules and functions. Follow existing firmware conventions such as `note4_*.cc` filenames and `k`-prefixed constants such as `kTag`.

## Testing Guidelines

Run `cargo test --locked` from `cli/`. Use descriptive names such as `device_info_and_backup_roundtrip`, `#[tokio::test]` for async tests, and `MockTransport` for hardware-free command tests. CI tests the CLI on macOS and Windows and builds the firmware. CI has no coverage threshold. For device-facing changes, report any hardware checks you ran.

## Commit & Pull Request Guidelines

Follow the scoped commit style in Git history, such as `feat(firmware): ...`, `fix(cli): ...`, and `chore(release): ...`. Open PRs against `main`, summarize the change, link related issues, and list validation performed. Verify new desktop plugins and include a 400×300 preview screenshot when applicable.

## Agent Instructions

Obtain explicit user confirmation before running `git commit` or deleting any file or directory.
