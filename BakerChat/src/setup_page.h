#pragma once
// The inline first-run configuration page. Kept in its own header so the HTTP
// server code stays readable; served as-is on GET /setup.
//
// The page is intentionally dependency-free (plain HTML/CSS/JS) and talks to
// /setup/models, /setup/config and /setup/save.

static const char* SETUP_HTML = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>BakerChat Setup</title>
<style>
  *{box-sizing:border-box}
  body{background:#141413;color:#e8e8e8;font-family:"HarmonyOS Sans SC",system-ui,-apple-system,sans-serif;
       display:flex;justify-content:center;align-items:center;min-height:100vh;margin:0;padding:24px}
  .box{background:#1c1c1e;padding:40px;border-radius:14px;width:520px;max-width:100%;
       box-shadow:0 8px 40px rgba(0,0,0,.5);border:1px solid #2a2a2c}
  h1{font-size:22px;margin:0 0 8px;color:#f7ff48;letter-spacing:.5px}
  .sub{font-size:13px;color:#888;margin-bottom:28px}
  label{display:block;margin:18px 0 8px;font-size:13px;color:#aaa;letter-spacing:.3px}
  input,select{width:100%;padding:11px 14px;
    background:#0d0d0e;border:1px solid #333;border-radius:8px;color:#eee;font-size:14px;
    font-family:inherit;transition:border-color .15s}
  input:focus,select:focus{outline:none;border-color:#f7ff48}
  button{margin-top:24px;width:100%;padding:13px;background:#f7ff48;border:none;
    border-radius:8px;font-size:15px;font-weight:600;cursor:pointer;color:#111;font-family:inherit;
    transition:background .15s}
  button:hover:not(:disabled){background:#e6ee3c}
  button:disabled{background:#444;cursor:wait;color:#888}
  #msg{margin-top:14px;font-size:13px;min-height:22px;line-height:1.5}
  .ok{color:#4ade80} .err{color:#f87171} .info{color:#fbbf24}
  .hint{margin-top:20px;font-size:12px;color:#666;line-height:1.7;
        padding-top:16px;border-top:1px solid #2a2a2c}
  .hint a{color:#f7ff48;text-decoration:none}
  .hint a:hover{text-decoration:underline}
  .field-hint{margin-top:6px;font-size:12px;color:#777;line-height:1.5}
  .hidden{display:none}
  code{color:#ccc}
</style>
</head>
<body>
<div class="box">
  <h1>//BAKER/</h1>
  <div class="sub">First-run setup &middot; stored locally, encrypted</div>

  <label for="provider">Provider</label>
  <select id="provider" onchange="onProviderChange()">
    <option value="openai">OpenAI</option>
    <option value="anthropic">Anthropic (Claude)</option>
    <option value="gemini">Google Gemini</option>
    <option value="xai">xAI (Grok)</option>
    <option value="mistral">Mistral AI</option>
    <option value="groq">Groq</option>
    <option value="openrouter">OpenRouter</option>
    <option value="agnes">Agnes</option>
    <option value="deepseek">DeepSeek</option>
    <option value="kimi">Kimi (Moonshot)</option>
    <option value="siliconflow">SiliconFlow</option>
    <option value="dashscope">Qwen (DashScope)</option>
    <option value="custom">Custom (OpenAI-compatible)</option>
  </select>

  <label id="regionLabel" class="hidden" for="region">Region</label>
  <select id="region" class="hidden">
    <option value="cn">.cn mainland region (api.agnes-ai.cn)</option>
    <option value="com">.com international region (api.agnes-ai.com)</option>
  </select>

  <label id="baseUrlLabel" class="hidden" for="base_url">Base URL</label>
  <input id="base_url" type="text" class="hidden"
         placeholder="https://api.example.com/v1" autocomplete="off" spellcheck="false">

  <label for="key">API key</label>
  <input id="key" type="password" placeholder="sk-... (leave blank to keep the saved key)"
         autocomplete="off" spellcheck="false">

  <label for="model">Model</label>
  <input id="model" type="text" list="modelList" placeholder="Model ID"
         autocomplete="off" spellcheck="false">
  <datalist id="modelList"></datalist>

  <label for="host_model">Host model (optional)</label>
  <input id="host_model" type="text"
         placeholder="Leave blank to use the provider's cheapest model"
         autocomplete="off" spellcheck="false">
  <div class="field-hint">Used by group chats to pick the next speaker. Leaving it
    blank uses the provider's cheapest tier, which saves a lot of tokens.</div>

  <button id="btn" onclick="save()">Verify &amp; Save</button>
  <div id="msg"></div>

  <div class="hint">
    The key is stored encrypted in <code>config/settings.dat</code> and never uploaded
    to any server.<br>
    <span id="hintText"></span>
  </div>
</div>
<script>
// Per-provider hint shown under the form.
const HINTS = {
  openai:      'Get a key: <a href="https://platform.openai.com/api-keys" target="_blank">platform.openai.com</a>',
  anthropic:   'Get a key: <a href="https://console.anthropic.com/" target="_blank">console.anthropic.com</a>',
  gemini:      'Get a key: <a href="https://aistudio.google.com/apikey" target="_blank">aistudio.google.com</a>',
  xai:         'Get a key: <a href="https://console.x.ai/" target="_blank">console.x.ai</a>',
  mistral:     'Get a key: <a href="https://console.mistral.ai/" target="_blank">console.mistral.ai</a>',
  groq:        'Get a key: <a href="https://console.groq.com/keys" target="_blank">console.groq.com</a>',
  openrouter:  'Get a key: <a href="https://openrouter.ai/keys" target="_blank">openrouter.ai</a>',
  agnes:       'Get a key: <a href="https://api.agnes-ai.cn/" target="_blank">api.agnes-ai.cn</a>',
  deepseek:    'Get a key: <a href="https://platform.deepseek.com/" target="_blank">platform.deepseek.com</a>',
  kimi:        'Get a key: <a href="https://platform.kimi.com/" target="_blank">platform.kimi.com</a>',
  siliconflow: 'Get a key: <a href="https://cloud.siliconflow.cn/" target="_blank">cloud.siliconflow.cn</a>',
  dashscope:   'Get a key: <a href="https://bailian.console.aliyun.com/" target="_blank">Alibaba Cloud Model Studio</a>',
  custom:      'Any endpoint compatible with the OpenAI Chat Completions API. '
             + 'Set the Base URL down to the <code>/v1</code> level.'
};

// The model catalog comes from /setup/models (same data used by the caller).
let CATALOG = {};

function catalogOf(p) {
  return CATALOG[p] || { default: '', models: [] };
}

function onProviderChange() {
  const p = document.getElementById('provider').value;
  const isAgnes = (p === 'agnes');
  const isCustom = (p === 'custom');

  // Region only applies to Agnes.
  document.getElementById('regionLabel').classList.toggle('hidden', !isAgnes);
  document.getElementById('region').classList.toggle('hidden', !isAgnes);

  // Base URL is only shown for the custom provider.
  document.getElementById('baseUrlLabel').classList.toggle('hidden', !isCustom);
  document.getElementById('base_url').classList.toggle('hidden', !isCustom);

  // Fill the suggestion list with the provider's models and pick the default.
  const info = catalogOf(p);
  const list = document.getElementById('modelList');
  list.innerHTML = '';
  (info.models || []).forEach(m => {
    const o = document.createElement('option');
    o.value = m;
    list.appendChild(o);
  });

  const input = document.getElementById('model');
  input.value = info.default || '';
  input.placeholder = isCustom ? 'Model ID supported by your endpoint' : 'Model ID';

  document.getElementById('hintText').innerHTML = HINTS[p] || '';
}

async function loadCatalog() {
  try {
    const r = await fetch('/setup/models', { cache: 'no-store' });
    if (r.ok) CATALOG = await r.json();
  } catch (e) {
    console.warn('[Setup] Failed to load the model catalog; type a model ID manually', e);
  }
  onProviderChange();
}

async function save() {
  const key = document.getElementById('key').value.trim();
  const provider = document.getElementById('provider').value;
  const region = document.getElementById('region').value;
  const base_url = document.getElementById('base_url').value.trim();
  const model = document.getElementById('model').value.trim();
  const host_model = document.getElementById('host_model').value.trim();
  const msg = document.getElementById('msg');
  const btn = document.getElementById('btn');

  // The key may be left blank to reuse the saved one (e.g. only changing models).
  if (provider === 'custom' && !base_url) {
    msg.className = 'err'; msg.textContent = 'Custom provider requires a Base URL'; return;
  }
  if (provider === 'custom' && !model) {
    msg.className = 'err'; msg.textContent = 'Custom provider requires a model ID'; return;
  }

  btn.disabled = true;
  btn.textContent = 'Verifying...';
  msg.className = 'info';
  msg.textContent = 'Connecting to ' + provider + '...';

  try {
    const r = await fetch('/setup/save', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        api_key: key,
        provider: provider,
        base_url: base_url,
        region: region,
        model: model,
        host_model: host_model
      })
    });
    const j = await r.json();
    if (j.ok) {
      msg.className = 'ok';
      msg.textContent = 'Saved. Redirecting...';
      setTimeout(() => location.href = '/', 1000);
    } else {
      msg.className = 'err';
      msg.textContent = j.error || 'Verification failed';
      btn.disabled = false;
      btn.textContent = 'Verify & Save';
    }
  } catch (e) {
    msg.className = 'err';
    msg.textContent = 'Network error: ' + e.message;
    btn.disabled = false;
    btn.textContent = 'Verify & Save';
  }
}

// Populate the form from an existing config (the API key is never echoed back).
async function loadCurrentConfig() {
  try {
    const r = await fetch('/setup/config', { cache: 'no-store' });
    if (!r.ok) return;
    const c = await r.json();
    const msg = document.getElementById('msg');
    if (!c || !c.ok) {
      // Distinguish "not configured" from "configured but corrupted".
      const WHY = {
        no_file: 'No configuration file found yet. Fill in the form and save.',
        empty_file: 'The configuration file exists but is empty (the last write may have been blocked). Please fill in the form and save again.',
        decrypt_failed: 'The configuration file is corrupted or cannot be decrypted. Save again to overwrite it.',
        no_key: 'The configuration file has no API key. Please fill it in and save.'
      };
      if (msg) {
        msg.className = 'info';
        msg.textContent = 'Info: ' + (WHY[c && c.status] || 'Not configured yet.');
      }
      return;
    }
    if (c.provider) document.getElementById('provider').value = c.provider;
    if (c.region) document.getElementById('region').value = c.region;
    onProviderChange();   // refresh model suggestions and field visibility
    if (c.base_url) document.getElementById('base_url').value = c.base_url;
    if (c.model) document.getElementById('model').value = c.model;
    if (c.host_model) document.getElementById('host_model').value = c.host_model;
    if (msg) {
      msg.className = 'ok';
      msg.textContent = 'Existing configuration detected (the key is hidden; leave the key blank to keep it).';
    }
  } catch (e) {
    console.warn('[Setup] Failed to read the current config; showing the default form', e);
  }
}

// Page init.
(async function init() {
  await loadCatalog();
  await loadCurrentConfig();
})();
</script>
</body>
</html>)HTML";
