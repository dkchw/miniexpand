#!/usr/bin/env bash
set -euo pipefail

BIN="$1"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

export XDG_CONFIG_HOME="$TMP/config"
export XDG_STATE_HOME="$TMP/state"
export XDG_RUNTIME_DIR="$TMP/runtime"
mkdir -p "$XDG_CONFIG_HOME/miniexpand" "$XDG_RUNTIME_DIR"

cat > "$XDG_CONFIG_HOME/miniexpand/config.json" <<'JSON'
{
  "schemaVersion": 1,
  "profiles": {
    "medicine": {
      "enable": true,
      "priority": 80,
      "snippets": {
        ":dka": { "replace": "Diabetic ketoacidosis", "description": "DKA" }
      }
    },
    "laboratory": {
      "enable": false,
      "priority": 40,
      "snippets": {
        ":pt": { "replace": "Prothrombin time" }
      }
    }
  },
  "presets": {
    "clinical": { "profiles": ["medicine"] },
    "lab": { "profiles": ["laboratory"] }
  }
}
JSON

"$BIN" validate >/dev/null
"$BIN" status --json | grep -q '"pendingChanges": 0'
test "$("$BIN" get :dka)" = "Diabetic ketoacidosis"

# Not found returns exit 3
set +e
"$BIN" get :missing >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 3

# Add via stdin with literal ${}, quotes, newline
printf 'Line 1 ${x} "q"\nLine 2\n' | "$BIN" snippet add medicine :tmpl --stdin >/dev/null
test "$("$BIN" get :tmpl)" = $'Line 1 ${x} "q"\nLine 2'

# Duplicate add rejected without --replace (exit 2)
set +e
"$BIN" snippet add medicine :tmpl --text "dup" >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 2

# Pause preserves lookup/get
"$BIN" pause >/dev/null
"$BIN" status --json | grep -q '"paused": true'
test "$("$BIN" get :dka)" = "Diabetic ketoacidosis"
"$BIN" resume >/dev/null

# Priority & preset
"$BIN" preset apply lab >/dev/null
test "$("$BIN" get :pt)" = "Prothrombin time"
"$BIN" preset apply clinical >/dev/null

# Export valid Nix (single, relative, module)
MOD="$("$BIN" export --format nix --module)"
echo "$MOD" | grep -q '^{ ... }: {'
echo "$MOD" | grep -q '\\${x}'
if command -v nix-instantiate >/dev/null 2>&1; then
  nix-instantiate --parse -E "$MOD" >/dev/null
fi

# Remove permanent snippet rejected (exit 2), temporary allowed
set +e
"$BIN" snippet remove medicine :dka >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 2

"$BIN" snippet remove medicine :tmpl >/dev/null
set +e
"$BIN" get :tmpl >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 3

# Non-interactive reset without --yes fails with exit 2
set +e
"$BIN" reset </dev/null >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 2

"$BIN" reset --yes >/dev/null
"$BIN" status --json | grep -q '"pendingChanges": 0'

# activation-reset discards changes and publishes new token
"$BIN" snippet add medicine :tmp --text "bye" >/dev/null
"$BIN" internal activation-reset --state-dir "$XDG_STATE_HOME/miniexpand" --runtime-dir "$XDG_RUNTIME_DIR" 2>&1 | grep -q 'discarded 1'
"$BIN" status --json | grep -q '"pendingChanges": 0'

# doctor runs cleanly
"$BIN" doctor --json | grep -q '"baseConfigValid": true'

echo "All CLI integration tests passed."
