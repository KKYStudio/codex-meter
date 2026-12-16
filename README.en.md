# Codex Meter for macOS

[简体中文](README.md) · MIT · Independent community project, unaffiliated with OpenAI

See token usage per turn, check subscription allowances and find sessions by project. **1.11 Beta 1.**

At launch, Meter uses Simplified Chinese for Chinese macOS language preferences and English otherwise. Choose **Stats → Language** or **Language / 语言** in the menu bar to override this. The setting stays on this Mac. Session text and filenames stay in their original language.

![Dark Pro 100 overview and light Plus usage panel with synthetic data](preview.png)

## Download · Apple Silicon only

[Download DMG](https://github.com/KKYStudio/codex-meter/releases/download/v1.11.0-beta.1/Codex-Meter-1.11-arm64.dmg) for M-series Macs targeting macOS 14+. Drag the app into Applications, eject the image and open the installed copy. Use Codex locally first. No build tools required.

**Ad hoc signed, not notarized.** macOS may block first launch. Verify the source and checksum and consult [Apple’s safety guidance](https://support.apple.com/102445). Existing portable history is not imported. Update MCP paths if you move the app.

## Build and run

Use macOS 14 or newer with Xcode Command Line Tools, Python 3, Homebrew and local Codex session logs. In the extracted project directory run

```sh
brew install zstd
./build.sh
open "Codex 用量计.app"
```

The build targets the current Mac and is signed locally. New installs save history in `~/Library/Application Support/Codex Meter`. Outside /Applications, existing portable databases beside the app are still used. Run `./package-dmg.sh` after building to package the app.

- **概览** shows the latest turn. **任务** opens turn details. **统计** shows subscription usage. Press ⌘R to refresh and ⌘K to find a session.
- In **统计 → 账户额度**, the 5-hour control offers automatic display (自动), always show (显示) and hide (隐藏). The default follows the latest log snapshot. Missing readings stay unavailable. The two limits reset independently.
- **账户变化** is the change in account usage during a turn. Parallel activities can share the same change. **本轮推算** estimates one task's share using a sample of non-overlapping intervals and relative standard-speed model rates. The token equivalents reflect the current workload. They are estimates and may differ from actual allowance use.
- The optional CLI and MCP expose local usage data. Run `"Codex 用量计.app/Contents/MacOS/Meter" --quota` for a JSON snapshot. MCP is off by default. The [Chinese guide](README.md) includes the full tool list and data format.

## Desktop and CLI

Use the sidebar to switch between Desktop, CLI and All. CLI runs use the matching project or their working directory. Expand a repeated title to inspect individual runs. All includes subagents and unclassified sessions.

When available, the panel matches session IDs in `~/.hermes/state/codex-cost.jsonl`. A Hermes directory label only indicates the working directory. Meter counts each indexed session once. Ephemeral or remote runs missing from the local Codex index are excluded. The CLI exposes `local_usage.by_channel` via `--usage`, and MCP returns `by_channel` via `get_usage`.

![CLI sidebar with synthetic data in Chinese](cli-preview.png)

## Privacy and compatibility

Metering reads local records without model calls, background polling or changes to Codex conversations. Local aliases stay in app preferences. Browsing online prompts is optional. Generating an AI handoff explicitly invokes Codex CLI with a temporary fork, sends available conversation context to OpenAI and consumes allowance. Local excerpts remain the default.

The local Codex database format may change. Pro 100 was checked on an Apple Silicon Mac. Plus dual windows, 5-hour-only records and independent resets were tested with synthetic data. Other plans and Intel Macs still need real-world verification.

When reporting an issue, include your OS, processor, Codex version, plan name and the affected window. Please use synthetic examples. Keep logs, credentials, identifiers, real conversations and exports private.
