# Arca Showcases (`0.2026.12`)

Official collection of **Arca** real-world example apps, automated end-to-end tests, and playground snippets.

## Structure
- **`examples/`** — Production-style reference applications:
  - `mini-lumbung` — Object storage HTTP API (`arca-web` + `arca-sqlite` + `arca-crypto`)
  - `my-ai-router` — LLM gateway & SSE streaming router (`interface`/`implements`, `T ! E`, Per-Request Arena)
  - `arca-notes` — Native macOS desktop notes app (`arca-desk` `WKWebView` + `arca-sqlite`)
- **`tests/`** — Automated End-to-End & Known-Answer Test suites (`./tests/run_all.sh`)
- **`playground/`** — Quick-start language snippets (`./playground/run_playground.sh`)
