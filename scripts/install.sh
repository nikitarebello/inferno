#!/usr/bin/env bash
# Run inside WSL from the project folder:  bash scripts/install.sh
set -euo pipefail
cd "$(dirname "$0")/.."
DIR="$(pwd)"
RUN_USER="$(id -un)"

[ "$RUN_USER" != root ] || { echo "Run as your normal user, not root."; exit 1; }
case "$DIR" in /mnt/*) echo "Copy the project into your Linux home (e.g. ~/inferno), not /mnt/c."; exit 1;; esac
case "$DIR" in *" "*) echo "The folder path must not contain spaces."; exit 1;; esac
[ "$(ps -p 1 -o comm=)" = systemd ] || { echo "systemd is off. See README step 3."; exit 1; }

sudo apt-get update
sudo apt-get install -y python3-venv python3-pip curl
python3 -m venv .venv
.venv/bin/pip install --upgrade pip
.venv/bin/pip install -r requirements.txt

[ -f .env ] || cp .env.example .env
chmod 600 .env
for key in API_BEARER_TOKEN DEVICE_TOKEN DEVICE_TOKEN_N DEVICE_TOKEN_M; do
  if grep -q "^${key}=$" .env; then
    sed -i "s/^${key}=$/${key}=$(python3 -c 'import secrets;print(secrets.token_urlsafe(32))')/" .env
  fi
done
mkdir -p data secrets
chmod 700 data secrets

for f in deploy/systemd/*; do
  sed -e "s|@USER@|$RUN_USER|g" -e "s|@DIR@|$DIR|g" "$f" | sudo tee "/etc/systemd/system/$(basename "$f")" >/dev/null
done
sudo systemctl daemon-reload
sudo systemctl enable --now hp-context-server hp-context-device hp-context-backup.timer hp-context-brain.timer
sleep 3
curl -fsS http://127.0.0.1:8000/health && echo
echo "Done. Next: put OPENROUTER_API_KEY in .env, run .venv/bin/python scripts/setup_apple.py, then restart."
