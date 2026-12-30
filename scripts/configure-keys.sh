#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
[ -f .env ] || cp .env.example .env
chmod 600 .env

set_env() {
  local key="$1" value="$2"
  KEY_NAME="$key" KEY_VALUE="$value" python3 - <<'PY'
import os
from pathlib import Path
p = Path(".env")
lines = p.read_text().splitlines() if p.exists() else []
key, value = os.environ["KEY_NAME"], os.environ["KEY_VALUE"]
prefix = key + "="
out, replaced = [], False
for line in lines:
    if line.startswith(prefix):
        if not replaced:
            out.append(prefix + value)
            replaced = True
    else:
        out.append(line)
if not replaced:
    out.append(prefix + value)
p.write_text("\n".join(out) + "\n")
PY
}

printf "OpenRouter API key (required): "
read -r -s OPENROUTER_KEY
printf "\n"
[ -n "$OPENROUTER_KEY" ] || { echo "OpenRouter key cannot be empty."; exit 1; }
set_env OPENROUTER_API_KEY "$OPENROUTER_KEY"
unset OPENROUTER_KEY

printf "Tavily API key (optional; press Enter to keep current): "
read -r -s TAVILY_KEY
printf "\n"
[ -z "$TAVILY_KEY" ] || set_env TAVILY_API_KEY "$TAVILY_KEY"
unset TAVILY_KEY

echo "Enable paid OpenRouter models? This can incur charges. Type YES to enable:"
read -r PAID
if [ "$PAID" = "YES" ]; then
  set_env ALLOW_PAID_MODELS true
  read -r -p "Fast model ID [openrouter/free]: " FAST
  read -r -p "Deep model ID [openrouter/free]: " DEEP
  [ -z "$FAST" ] || set_env LLM_MODEL_FAST "$FAST"
  [ -z "$DEEP" ] || set_env LLM_MODEL_DEEP "$DEEP"
else
  set_env ALLOW_PAID_MODELS false
  set_env LLM_MODEL_FAST openrouter/free
  set_env LLM_MODEL_DEEP openrouter/free
fi
chmod 600 .env
echo "Keys saved to .env (not printed). Restart Inferno with:"
echo "sudo systemctl restart hp-context-server hp-context-device"
