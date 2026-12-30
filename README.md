# inferno

Personal context server on your HP laptop, with an ESP32 OLED + microphone client.

## How it fits together

```
 iCloud Calendar <--CalDAV--+                              +--> OpenRouter (chat + speech-to-text)
 Quercus feed (on demand) --+                              |
                            v                              |
   +--------------- HP laptop: Windows -> WSL2 Ubuntu ---------------+
   |  :8000 full API + web page        :8001 device API (screen,voice)|
   |             SQLite (WAL) + daily backup                          |
   +----------|---------------------------------|---------------------+
      tailscale serve (:443, private)    tailscale funnel (:8443) or home LAN
              |                                 |
        iPhone / main laptop              ESP32 + OLED + mic
```

Voice pipeline: hold button -> ESP32 streams 16 kHz audio -> server transcribes -> agent runs tools -> short answer on OLED.

## What changed from your spec, and why

| Change | Reason |
|---|---|
| CalDAV (`app/connectors/apple_cal.py`) instead of Google libraries/OAuth | Apple Calendar has no Google-style OAuth. `credentials.json` holds your Apple ID + app-specific password; `token.json` caches calendar addresses. |
| Second small app on `:8001` with its own `DEVICE_TOKEN` | An ESP32 cannot run the normal Tailscale client. It gets only "read screen" and "send voice"; it cannot approve deletes. |
| Added tasks, course notes, Quercus feed import, web page, CLI, undo, backups | Needed for "what do I have to do for each class". |
| Tailscale runs on Windows, not inside WSL | Tailscale recommends this; running it in WSL has MTU problems. |

## Setup (on the HP laptop unless stated)

### 1. Accounts and keys

Inferno defaults to `openrouter/free` for both chat routes and `fish-audio/transcribe-2-pro:free` for voice transcription. Paid model IDs are blocked by default. Set ALLOW_PAID_MODELS=true to explicitly permit paid OpenRouter models; this can incur charges. Free endpoints may be busy or rate-limited.
1. **OpenRouter**: create a key at https://openrouter.ai/settings/keys. OpenRouter is the single model gateway. Keep ALLOW_PAID_MODELS=false for free-only use, or explicitly enable paid models and choose model IDs in .env.
2. **Apple**: at https://account.apple.com > Sign-In and Security > App-Specific Passwords, create one named `inferno` (needs two-factor authentication). Never use your normal password.
3. **Tailscale**: create a free account. In the admin console, DNS page, enable **MagicDNS** and **HTTPS Certificates**.

### 2. Windows and HP settings
- Run Windows Update, then set Active Hours so reboots happen overnight.
- BIOS (tap F10 at power-on): if present, set battery care / HP Battery Health Manager to maximize battery health, and enable "power on after power loss". Many consumer models have neither.
- Keep it plugged in, on a hard surface with the vents clear. Check that it is not hot after an hour with the lid closed.

### 3. WSL2 + Ubuntu
PowerShell as Administrator:
```powershell
wsl --install -d Ubuntu
wsl --update
```
Reboot if asked, open **Ubuntu**, create your Linux user. Then in Ubuntu:
```bash
grep -q "systemd=true" /etc/wsl.conf 2>/dev/null || printf '[boot]\nsystemd=true\n' | sudo tee -a /etc/wsl.conf
```
PowerShell: `wsl --shutdown`, then reopen Ubuntu. `ps -p 1 -o comm=` must print `systemd`.

### Configure model and search keys

The keys belong on the computer/Ubuntu instance running the Inferno server, not on every browser laptop or ESP32. Client laptops only need the server URL and API bearer token.

- OpenRouter (required): https://openrouter.ai/settings/keys — powers the LLM, tool calls and research explanations.
- Tavily (optional): https://tavily.com/ — improves live web/news search. If omitted, Inferno uses its no-key DuckDuckGo fallback.

On Ubuntu/WSL, from the repository directory:

```bash
bash scripts/configure-keys.sh
sudo systemctl restart hp-context-server hp-context-device
sudo systemctl status hp-context-server --no-pager -l
```

On Windows PowerShell 7+, from the repository directory:

```powershell
.\scripts\configure-keys.ps1
```

If the server runs inside WSL, the recommended method is to run the Ubuntu script inside WSL. After editing keys, restart the WSL systemd services from Ubuntu. Never paste keys into chat, commit .env, or put server keys in ESP32 firmware.

Paid models are disabled by default. To use stronger OpenRouter models, the setup script asks for explicit confirmation and lets you set LLM_MODEL_FAST and LLM_MODEL_DEEP. Check the provider's current model catalogue and pricing before enabling; requests can incur charges.

### 4. Install the server
Put `inferno.zip` in the laptop's Windows Downloads folder. In Ubuntu:
```bash
sudo apt-get update && sudo apt-get install -y unzip nano
WINHOME="$(wslpath "$(cmd.exe /c 'echo %USERPROFILE%' 2>/dev/null | tr -d '\r')")"
cd ~ && unzip "$WINHOME/Downloads/inferno.zip" && cd ~/inferno
bash scripts/install.sh
bash scripts/configure-keys.sh               # securely enter OpenRouter + optional Tavily keys
.venv/bin/python scripts/setup_apple.py    # Apple ID, app password, pick calendar
sudo systemctl restart hp-context-server hp-context-device
```
`install.sh` writes `/etc/systemd/system/hp-context-server.service` (plus the device and backup units) with your username and path filled in, and generates both tokens.

### 5. Keep it running with the lid closed
PowerShell as Administrator:
```powershell
Expand-Archive "$env:USERPROFILE\Downloads\inferno.zip" "$env:USERPROFILE\Downloads\inferno-win" -Force
cd "$env:USERPROFILE\Downloads\inferno-win\inferno\deploy\windows"
powershell -ExecutionPolicy Bypass -File .\setup-windows.ps1 -Distro Ubuntu
wsl --shutdown
Start-ScheduledTask inferno-wsl-keepalive
```
The script runs these lid/sleep commands, writes `%USERPROFILE%\.wslconfig`, and adds a startup task:
```powershell
powercfg /change standby-timeout-ac 0
powercfg /change hibernate-timeout-ac 0
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
powercfg /setactive SCHEME_CURRENT
```

### 6. Tailscale
Install Tailscale **for Windows** (https://tailscale.com/download), sign in, and in the tray menu enable **Preferences > Run unattended**. Then in PowerShell:
```powershell
tailscale serve --bg 8000
tailscale serve status
```
This prints your private address, `https://<pc-name>.<tailnet>.ts.net` (proxying `127.0.0.1:8000`). Install Tailscale on your iPhone and main laptop with the same account, open that address, and paste `API_BEARER_TOKEN` into the page. On iPhone: Share > Add to Home Screen.

Show your tokens (in Ubuntu): `grep TOKEN ~/inferno/.env`

### 7. Let the ESP32 reach the server (choose one)

**A. From anywhere (Funnel).** Public HTTPS URL, protected by `DEVICE_TOKEN`; only the device app is exposed.
```powershell
tailscale funnel --bg --https=8443 8001
```
`SERVER_URL` = `https://<pc-name>.<tailnet>.ts.net:8443`. The first run may give you a link to enable Funnel.

**B. Home Wi-Fi only (nothing public, but plain HTTP on your LAN).**
```powershell
netsh interface portproxy add v4tov4 listenaddress=0.0.0.0 listenport=8001 connectaddress=127.0.0.1 connectport=8001
New-NetFirewallRule -DisplayName "inferno-device" -Direction Inbound -Protocol TCP -LocalPort 8001 -Action Allow -Profile Private
ipconfig
```
`SERVER_URL` = `http://<laptop IPv4 from ipconfig>:8001`. Reserve that IP in your router, and set the Wi-Fi network to Private in Windows.

### 8. Load your classes
In Ubuntu, edit the example with your real timetable (one row per weekly block, with term start/end dates):
```bash
cd ~/inferno && nano examples/timetable.csv
.venv/bin/python scripts/inf.py timetable examples/timetable.csv
```
**Quercus deadlines:** Quercus > Calendar > **Calendar Feed**, copy the link into `QUERCUS_ICS_URL` in `.env`, restart, then:
```bash
.venv/bin/python scripts/inf.py quercus
```
Or just say "refresh my Quercus deadlines". It only imports when asked. Use the course code (e.g. `ECE302H1` or `ECE302`) in your CSV so assignments match their course.

### 9. Daily use
```bash
alias inf='~/inferno/.venv/bin/python ~/inferno/scripts/inf.py'
inf now
inf add "Finish prelab" -c EXAMPLE101 -d 2027-01-12T23:59
inf todo
inf note EXAMPLE101 "Midterm covers chapters 1-4"
inf ask "What do I need to do for EXAMPLE101 this week?"
inf ask --deep "Plan my evenings around these deadlines"
inf approvals
inf approve 1
inf undo 1
```
Deleting a repeating event removes **all** repeats; the approval says so. Undo restores it.

## N's Brain and M's Brain

The dashboard now opens with a simple user chooser, like a multi-user streaming service. Choose N's space or M's space; each space shows only that person's timetable, to-do list and Brain. The AI assistant remains a shared top-level feature, and its conversations use the currently selected profile's context. Timetable CSVs, Brain records, research lists, AI history and to-do tasks are profile-scoped. The course catalogue, dynamic schedule/course-note tables, Apple Calendar, location state and approval requests are still shared; do not store private profile-specific information in those shared areas.

- **Shared core interests in both Brains:** technology and semiconductor stocks; quantum mechanics and quantum information; particle/high-energy physics; consciousness and neuroscience; mathematics; and AI for scientific discovery. Each profile can add its own interests without losing this shared core.
- **Research discovery:** arXiv latest-submission search matched against each Brain's interests, with up to 12 new candidates in a daily brief. Discovery never silently adds papers to a reading list.
- **Reading list:** explicitly save a discovered paper, then track it as To read, Reading, Read or Archived.
- **Technology markets:** Yahoo Finance quotes for NVIDIA, Microsoft, Alphabet, Amazon, Meta, Tesla, AMD, TSMC, Broadcom, Palantir, Oracle and ASML, plus S&P 500 and NASDAQ Composite. Anthropic is private and has no public ticker. Quotes may be delayed and are informational, not trading-grade.
- **Science and AI discovery radar:** both profiles receive separate daily feeds for AI-and-mathematics reports, AI-and-physics reports, consciousness research and frontier-model research from OpenAI, Anthropic and other labs, plus quantum/particle-physics news.
- **Proof-quality discipline:** radar entries are explicitly labelled unverified leads. A headline or model claim is not accepted as a mathematical proof or physics result. The assistant should identify the precise problem, link the primary paper or lab announcement, explain the proposed proof/derivation step by step, state assumptions and limitations, and distinguish peer-reviewed/independently checked work from a claim that still needs expert verification. Current free search feeds do not themselves establish that an AI has solved a problem.
- **Research Intelligence Engine:** a profile-isolated scholarly discovery pipeline scans arXiv across AI-assisted mathematics and theorem proving, quantum physics, particle/high-energy physics, consciousness/neuroscience and AI-for-science. Candidates are ranked against each profile's interests and persisted independently.
- **AI paper analysis:** selecting a candidate asks the configured free OpenRouter model to explain the problem, claims, method/proof strategy, assumptions, limitations and relevance. The engine first attempts to retrieve readable ar5iv HTML full text and falls back to title/abstract when unavailable. The evidence level is displayed.
- **Scientific integrity:** AI-generated explanations are explicitly not proof verification. The model is instructed not to invent proof steps, equations or results; it must distinguish paper claims from independently established facts. The service forces every report to remain marked not independently verified, even when full text is available. For a genuinely verified breakthrough, a human or formal verification pipeline must inspect the original argument and independent review.
- **Daily operation:** the existing daily brief job triggers a research scan for each profile. A manual “Scan research” action is also available in each Brain. Scans are bounded, network failures are recorded per topic, and results remain profile-isolated.
- **API:** `GET /brain/{n|m}/research`, `POST /brain/{n|m}/research/discover?limit=20`, `GET /brain/{n|m}/research/{source_id}`, and `POST /brain/{n|m}/research/{source_id}/analyze`. The shared assistant also has research scan and analysis tools.
- **Persistent context:** save memories, projects, interests and goals. Each profile's saved context is supplied to the shared AI assistant, and the assistant can use tools to save/retrieve Brain context, discover papers, search the web and fetch market snapshots.

The daily briefing job refreshes both profiles at **07:00 in the server's local timezone**. It stores the five newest matching arXiv discoveries and market snapshot for the dashboard. It does not send a push notification or email yet; open the dashboard to view the brief. To run it manually:

```bash
cd ~/inferno
.venv/bin/python scripts/daily_brief.py
sudo systemctl status hp-context-brain.timer --no-pager
sudo systemctl start hp-context-brain.service
```

The live search, arXiv and quote sources are external services and can rate-limit, change format or be temporarily unavailable. Market data can be delayed and is informational, not trading-grade. Tavily is an optional search provider; when TAVILY_API_KEY is configured, Inferno uses its advanced search endpoint and falls back to DuckDuckGo if unavailable. The research index currently uses arXiv plus web announcements, not a comprehensive scholarly database.

## ESP32 display

### Parts
ESP32 DevKit (ESP32-WROOM-32), 0.96" SSD1306 I2C OLED 128x64, INMP441 I2S microphone, 2 push buttons, breadboard, jumpers, USB **data** cable. An ESP32-S3/C3 "mini" needs different pin numbers.

### Wiring
| Part pin | ESP32 |
|---|---|
| OLED VCC / GND | 3V3 / GND |
| OLED SDA / SCL | GPIO 21 / 22 |
| INMP441 VDD / GND | 3V3 / GND |
| INMP441 L/R | GND |
| INMP441 SCK / WS / SD | GPIO 26 / 25 / 33 |
| Talk button | GPIO 27 to GND |
| Page button | GPIO 14 to GND |

### Flash (from any computer with Arduino IDE 2)
1. Settings > Additional boards manager URLs: `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. Boards Manager: install **esp32 by Espressif Systems** (3.x).
3. Library Manager: **Adafruit SSD1306**, **Adafruit GFX Library**, **ArduinoJson** (accept dependencies).
4. In `firmware/inferno_display/`, copy `secrets.example.h` to `secrets.h` and fill it in.
5. Board **ESP32 Dev Module**, pick the port, Upload.

Controls: hold **Talk** (up to 10 s) and speak; tap **Page** to cycle Now / Next class / To do / Calendar / Last answer. `!2` in the title = 2 approvals waiting. `*` = last refresh failed.

Wi-Fi: 2.4 GHz only. For an iPhone hotspot, turn on **Maximize Compatibility**. Campus eduroam is not supported by this sketch; use the hotspot with Funnel.

## Smoke tests (in Ubuntu)
```bash
cd ~/inferno && TOKEN=$(grep ^API_BEARER_TOKEN= .env | cut -d= -f2)
curl -s http://127.0.0.1:8000/health
curl -s -H "Authorization: Bearer $TOKEN" http://127.0.0.1:8000/now
curl -s -H "Authorization: Bearer $TOKEN" "http://127.0.0.1:8000/calendar/events?hours_ahead=72"
curl -s -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{"prompt":"What is next today?","route":"fast"}' http://127.0.0.1:8000/ask
```

**Final check:** reboot the laptop, do not sign in, wait 3 minutes, and open the address on your phone. If it fails, sign in once; if it then works, the startup task needs your sign-in. Run `Get-ScheduledTaskInfo inferno-wsl-keepalive`, and re-run `setup-windows.ps1` with the correct account password. Then close the lid and test again after 30 minutes.

## Location (optional)
iPhone Shortcuts > Automation > "When I arrive at..." > **Get Contents of URL**: `https://<your address>/ingest/location`, method POST, header `Authorization: Bearer <API_BEARER_TOKEN>`, JSON body `{"zone": "campus"}`.

## Troubleshooting
| Symptom | Fix |
|---|---|
| Service not running | `journalctl -u hp-context-server -n 50 --no-pager` |
| `calendar_not_configured` / `calendar_unavailable` | Re-run `scripts/setup_apple.py` (changing your Apple password revokes app passwords) |
| `llm_error` 402, 404 or 429 | Free models can be rate-limited or temporarily unavailable. Retry later; keep model IDs set to `openrouter/free` or a `:free` variant. |
| Server dies when the terminal closes | `wsl --version` must be recent (`wsl --update`); check `.wslconfig` and the scheduled task |
| OLED blank | Check wiring; some modules use address `0x3D` instead of `0x3C` |
| Garbled or empty voice | L/R to GND; speak close; change `>> 14` to `>> 12` for more gain |
| ESP32 `server error -1` | Wrong `SERVER_URL`, funnel off, or the clock has not synced |

## Security and privacy
- `.env`, `secrets/` and `secrets.h` are git-ignored. An Apple app password can access more than the calendar (mail, contacts), so revoke it if the laptop is lost, and turn on Windows device encryption.
- Prompts, plus any calendar and task data the model reads, go to OpenRouter and the selected model provider. Voice audio is sent to the free Fish Audio transcription model through OpenRouter. Free models are rate-limited (currently 20 requests/minute and 50 requests/day without purchasing credits); failed requests can count toward the daily cap.
- The AI can add calendar events and tasks on its own, but can only *propose* deletions. Everything is in `action_log`.
- A stolen ESP32 holds `DEVICE_TOKEN` and your Wi-Fi password: change both. The device token can read your screen data and run voice commands (limited to 40 per hour).

## Tests
```bash
.venv/bin/pip install -r requirements-dev.txt && .venv/bin/pytest
```
