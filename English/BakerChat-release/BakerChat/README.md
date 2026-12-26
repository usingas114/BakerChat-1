# BakerChat · Local Edition (English)

An AI character-chat app built on the world of *Arknights: Endfield*.
**Runs locally · API keys stored encrypted · talks directly to the LLM provider of your choice**

> **Original Chinese edition** lives in the repository root (see [../README.md](../README.md)).

> This is the English edition of BakerChat. All application output, error messages,
> the setup page, character names and all 51 character prompts are in English. The chat
> frontend is built from the upstream bundle: its interface chrome is still Chinese,
> while character names, avatars and prompt previews are localized to English; a locale
> hook is exposed through `/v1/meta` for a future localized frontend build.

---

## Quick start

### 1. Get an API key

Create an account with any supported provider and get a key:

| Provider | Console |
|---|---|
| OpenAI | <https://platform.openai.com/api-keys> |
| Anthropic (Claude) | <https://console.anthropic.com/> |
| Google Gemini | <https://aistudio.google.com/apikey> |
| xAI (Grok) | <https://console.x.ai/> |
| Mistral AI | <https://console.mistral.ai/> |
| Groq | <https://console.groq.com/keys> |
| OpenRouter | <https://openrouter.ai/keys> |
| Agnes | <https://api.agnes-ai.cn/> |
| DeepSeek | <https://platform.deepseek.com/> |
| Kimi (Moonshot) | <https://platform.kimi.com/> |
| SiliconFlow | <https://cloud.siliconflow.cn/> |
| Qwen (DashScope) | <https://bailian.console.aliyun.com/> |
| Custom | Any endpoint compatible with the OpenAI Chat Completions API |

### 2. Run

Double-click `BakerChat.exe`.

- **First run:** the browser opens the setup page at `http://127.0.0.1:8000/setup`
- Choose a provider, paste the API key, pick a model (any model ID can be typed),
  optionally set a cheaper *host model* for group chats
- Click **Verify & Save** — you are redirected to the chat UI
- **Later runs:** the chat UI opens directly

### 3. Start chatting

- Pick one of the 51 characters on the left, or create a **group chat** with several
- Type in the input box at the bottom
- The model answers in character

---

## Features

- ✅ 51 characters, each with its own English character prompt
- ✅ Newest site characters included: Mimino, Ceobe and the playable Endministrator
- ✅ Crossover characters from *Alya Sometimes Hides Her Feelings in Russian*:
  Alisa, Masachika Kuze, Tatsuya Kenzaki, Yuki Suou, Ayano Kimishima,
  Chisaki Sarashina, Maria
- ✅ "Model House" AI mascots: Claude-chan, GPT-chan, DeepSeek-chan (Big Fish),
  Gemini-chan, Kimi-chan, Qwen-chan
- ✅ Group chat: several characters together, with weighted / round-robin / smart /
  assigned speaking modes and @-mentions
- ✅ Token saving: a lightweight "host" model picks the next speaker, receiving only
  the last 12 messages plus character names and one-line bios
- ✅ Memory isolation: in a group chat each character sees only that group's history,
  never your private chats with others
- ✅ Full multi-turn conversation context
- ✅ 13 providers including OpenAI, Anthropic, Google Gemini, xAI, Mistral, Groq and
  OpenRouter — OpenAI-compatible plus native Anthropic Messages and Gemini
  `generateContent` adapters
- ✅ API key encrypted in `config/settings.dat` and never uploaded
- ✅ Fully local: your data never leaves your computer
- ✅ Updated upstream frontend UI (chat.peilika.beer 4.4.7 build, December 2026:
  boot animation, avatars, emoji picker, settings panel, onboarding and more)

---

## Directory layout

```
BakerChat/
├── BakerChat.exe          main program
├── prompts/               character prompts (51 .md files, English file names)
│   ├── _default.txt       optional: fallback prompt when a character is missing
│   ├── _rules.txt         optional: shared rules appended to every character
│   ├── _bios.json         one-line bios used by the group-chat host model
│   └── {Name}.md          one prompt per character (e.g. Perlica.md)
├── web/                   frontend files (upstream UI bundle)
└── config/                created on first run
    └── settings.dat       encrypted API key + provider settings
```

Runtime data is written next to the executable:

```
data/
├── conversations.json     conversations and messages (schema v2)
├── imports.json           dedup keys for imported history
└── backups/               rolling conversation backups
```

---

## Customization

### Edit a character prompt

Edit `prompts\{Name}.md` (for example `prompts\Perlica.md`) and **restart the app**.
Prompt files are plain Markdown; keep the `## Page Introduction` heading if you want
the one-line bio to be derived automatically when `_bios.json` has no entry.

### Add shared rules

Create `prompts\_rules.txt`. Its content is appended to **every** character prompt.
For example, to require parenthesized action descriptions:

```
### Reply style rules
1. Every reply must contain a parenthesized description, e.g. (raises an eyebrow)
2. Dialogue is about two thirds, description about one third
3. Never output a parenthesized-only reply without dialogue
```

### Change the model

Open the setup page (`http://127.0.0.1:8000/setup`) while the app is running, or
delete `config/settings.dat` and restart to go through first-run setup again.

### Change the port

Edit `src/main.cpp` (`HttpServer server(8000, web_root);`) and rebuild.

---

## Build

Requirements: Visual Studio 2022/2026 with the C++ desktop workload (the project uses
toolset `v145`, Windows SDK 10), Windows 10+.

```
msbuild BakerChat.sln /p:Configuration=Release /p:Platform=x64
```

The executable is written to `dist\BakerChat.exe`. Packaging scripts:

- `pack.bat` — assembles `BakerChat-release\BakerChat` and `BakerChat.zip`
- `BakerChat.iss` — Inno Setup installer script
- `pacong.spec` — PyInstaller spec for the bundled helper

---

## FAQ

**Q: "API key is not configured"?**
A: Visit <http://127.0.0.1:8000/setup> and save a key.

**Q: Replies are slow or fail?**
A: Check that your network can reach the provider endpoint. Test from a console:

```
curl -H "Authorization: Bearer YOUR_KEY" https://api.openai.com/v1/models
```

For Anthropic use `x-api-key`, for Gemini use `x-goog-api-key`. If you use a proxy,
set a custom Base URL with the *Custom* provider.

**Q: Port 8000 is already in use?**
A: Edit `src/main.cpp` and rebuild, or stop the process using the port.

**Q: How do I uninstall?**
A: Delete the folder. No registry entries, no writes outside the folder.

**Q: Antivirus flags the executable?**
A: It is a false positive. The app encrypts its local settings (behaviour that looks
suspicious to heuristics), makes HTTP calls to LLM APIs, and is not code-signed.
All source code is included and reviewable; nothing is uploaded.
Report false positives to Microsoft:
<https://www.microsoft.com/en-us/wdsi/filesubmission>

---

## Disclaimer

- This is a **third-party fan project**, not affiliated with Hypergryph or the
  *Arknights: Endfield* team
- Character art and world-setting copyrights belong to Hypergryph
- **For learning and personal use only**
- You are responsible for any consequences of using it

---

## Open source

The UI resources are based on the original project by
[NCreeper233/endfield-baker-chat](https://github.com/NCreeper233/endfield-baker-chat).

The C++ local backend lives in `BakerChat/src`. Frontend resource copyright belongs
to the original author, Bilibili creator @Nuclear_Creeper
(NCreeper233/endfield-baker-chat).

---

## Credits

Thanks to Bilibili creator @Nuclear_Creeper for the UI frontend and character prompts.

Thanks to the community members who provided technical support.

And thanks to everyone who has cared about and supported this project.

---

## Version

- English edition: **1.1.4-en** (internationalization: English output,
  character names and prompts, 7 international providers added; frontend synced with
  the upstream 4.4.7 build)
- Based on BakerChat local edition 1.1.4
