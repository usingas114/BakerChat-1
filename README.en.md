# BakerChat · English Documentation

This repository hosts **two editions** of BakerChat, a local AI character-chat app
built on the world of *Arknights: Endfield*:

| Edition | Location | Documentation | UI language |
|---|---|---|---|
| Original (Chinese) | repository root — `BakerChat/`, `dist/`, `BakerChat-release/` | [README.md](README.md) (Chinese, default) | Chinese |
| English edition | [`English/`](English/README.md) (self-contained) | [English/README.md](English/README.md) | English names/prompts/output; chat UI chrome Chinese |

## English edition

`English/` is a complete, self-contained copy of the project:

```
English/
├── BakerChat/             C++ source + 51 English character prompts
├── dist/                  build output (BakerChat.exe + web/ + prompts/)
├── BakerChat-release/     packaged release (including BakerChat.zip)
├── BakerChat.sln / BakerChat.iss / pack.bat / pacong.spec / LICENSE
└── README.md              English edition guide
```

Key points of the English edition:

- 13 LLM providers: OpenAI, Anthropic (Claude), Google Gemini, xAI, Mistral,
  Groq, OpenRouter, plus Agnes, DeepSeek, Kimi, SiliconFlow, DashScope and a
  custom OpenAI-compatible endpoint
- Native Anthropic Messages and Gemini `generateContent` adapters
- All 51 character prompts translated to English; English display names and
  prompt file names (e.g. `Perlica`, `Yifeng`), including the new Mimino, Ceobe and
  Endministrator characters
- All application output, logs, error messages, the setup page and the packaging
  scripts are in English
- The vendored chat frontend is the upstream 4.4.7 prebuilt bundle (synced December
  2026); its interface chrome is still Chinese while character names, avatars and
  prompt previews are localized to English, and a locale hook is exposed via
  `/v1/meta` for a future localized frontend build

## Quick start (English edition)

1. Enter `English/` and run `dist\BakerChat.exe` (built and packaged under
   `dist/` and `BakerChat-release/`).
2. On first run the setup page opens at `http://127.0.0.1:8000/setup`.
3. Pick a provider, paste an API key, choose a model, **Verify & Save**, then chat.

To rebuild: open `English/BakerChat.sln` with Visual Studio (C++ desktop
workload, toolset v145) and build Release; the executable is written to
`English/dist/`. Use `English/pack.bat` to refresh `English/BakerChat-release/`.

## Original Chinese edition

The original edition is unchanged at the repository root. See [README.md](README.md)
for details (Chinese).
