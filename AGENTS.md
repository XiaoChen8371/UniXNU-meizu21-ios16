# AGENTS.md

Required reading before changing this repository:

1. [README.md](README.md) and [docs/status.md](docs/status.md): scope and current state.
2. [docs/architecture.md](docs/architecture.md): where each component lives and how the workspace is assembled.
3. [docs/pitfalls.md](docs/pitfalls.md): rules learned from failures.
4. [porting.toml](porting.toml): the device record. Update the findings or evidence of every area whose paths a change touches.
5. UniXNU contribution guide: https://unixnu.com/contributing/repository and https://unixnu.com/porting/records

Rules:

- Never commit Apple IPSW content, SDKs, kernelcaches, disk images, vendor firmware, or headers and images generated from them (see proprietary-files.txt and .gitignore).
- Edit the patch or overlay of a component, not an assembled workspace; regenerate the patch from a workspace with `diff -u` against the pinned upstream when a change is large.
- Files under `board/components/` are copied over kernel files at build time; edit the component copy.
- Read the serial log before concluding anything about a device behaviour; record device results separately from host results.
- Never log or echo Wi-Fi passwords or other credentials. Never send debug commands that make the phone produce sound.
- Flash only the boot partition of the current slot and userdata; keep boot images at 96 MiB with their AVB footer.
- Commit prefixes: `feat(<area>)`, `fix(<area>)`, `docs`, `build(<area>)`, `chore`.
