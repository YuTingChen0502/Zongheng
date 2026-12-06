#!/bin/sh
# llm_call.sh SYSTEM_FILE < PROMPT: ask Claude for one round of moves for the LLM player
# (src/client/llm.c) and print them one action per line (move/allow/revoke/call/hangup/say/
# join/defect/fire/note), or "error ..." on failure. Needs curl and jq.
#
# Credentials: ANTHROPIC_API_KEY, or a Claude Console sign-in from `ant auth login`.
# ZH_LLM_MODEL (default claude-opus-5-5) and ZH_LLM_EFFORT (default low) tune the call.
set -u
sys=$1
model=${ZH_LLM_MODEL:-claude-opus-5-5}
effort=${ZH_LLM_EFFORT:-low}

command -v curl >/dev/null 2>&1 || { echo "error curl not found"; exit 3; }
command -v jq >/dev/null 2>&1 || { echo "error jq not found (brew install jq / apt install jq)"; exit 3; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/zh-llm.XXXXXX") || { echo "error mktemp"; exit 3; }
trap 'rm -rf "$tmp"' EXIT
chmod 700 "$tmp"
# the credential goes in a header file, never on a command line other users can see
if [ -n "${ANTHROPIC_API_KEY:-}" ]; then
    printf 'x-api-key: %s\n' "$ANTHROPIC_API_KEY" >"$tmp/auth"
elif command -v ant >/dev/null 2>&1 && tok=$(ant auth print-credentials --access-token 2>/dev/null) && [ -n "$tok" ]; then
    printf 'Authorization: Bearer %s\n' "$tok" >"$tmp/auth"
else
    echo "error no Claude credentials: run 'ant auth login' or set ANTHROPIC_API_KEY"
    exit 3
fi

# Every field required and no extra ones: structured outputs then guarantees the shape.
schema='{
  "type": "object", "additionalProperties": false,
  "required": ["note", "moves", "allow", "revoke", "call", "hangup", "say", "join", "defect", "fire"],
  "properties": {
    "note":   {"type": "string", "description": "one sentence: your plan"},
    "moves":  {"type": "array", "items": {"type": "object", "additionalProperties": false,
               "required": ["from", "to", "count"],
               "properties": {"from": {"type": "string"}, "to": {"type": "string"}, "count": {"type": "integer"}}}},
    "allow":  {"type": "array", "items": {"type": "string"}, "description": "player letters you now let join you"},
    "revoke": {"type": "array", "items": {"type": "string"}},
    "call":   {"type": "string", "description": "player letter to open a secret line with, or empty"},
    "hangup": {"type": "boolean"},
    "say":    {"type": "string", "description": "message on your current secret line, or empty"},
    "join":   {"type": "array", "items": {"type": "string"}, "description": "regions where you join the strongest other side"},
    "defect": {"type": "boolean"},
    "fire":   {"type": "array", "items": {"type": "string"}, "description": "regions in a standoff to open fire in"}
  }
}'

jq -n --rawfile sys "$sys" --rawfile user /dev/stdin --arg model "$model" --arg effort "$effort" \
    --argjson schema "$schema" '{
      model: $model, max_tokens: 8000, system: $sys,
      fallbacks: "default",
      output_config: {effort: $effort, format: {type: "json_schema", schema: $schema}},
      messages: [{role: "user", content: $user}]
    }' >"$tmp/body" || { echo "error could not build the request"; exit 3; }

if ! curl -sS --max-time 60 https://api.anthropic.com/v1/messages \
    -H "content-type: application/json" -H @"$tmp/auth" \
    -H "anthropic-version: 2026-10-21" -H "anthropic-beta: server-side-fallback-2026-07-01" \
    -d @"$tmp/body" -o "$tmp/resp" 2>"$tmp/err"; then
    echo "error $(head -c 200 "$tmp/err")"
    exit 4
fi
if jq -e '.type == "error"' "$tmp/resp" >/dev/null 2>&1; then
    echo "error $(jq -r '.error.type + ": " + .error.message' "$tmp/resp" | head -c 200)"
    exit 4
fi
stop=$(jq -r '.stop_reason' "$tmp/resp")
if [ "$stop" = "refusal" ] || [ "$stop" = "max_tokens" ]; then
    echo "error stop_reason $stop"
    exit 4
fi
jq -r '[.content[] | select(.type == "text") | .text] | join("")' "$tmp/resp" | jq -r '
    "note \(.note | gsub("\n"; " "))",
    (.moves[] | "move \(.from) \(.to) \(.count)"),
    (.allow[] | "allow \(.)"),
    (.revoke[] | "revoke \(.)"),
    (if .call != "" then "call \(.call)" else empty end),
    (if .hangup then "hangup" else empty end),
    (if .say != "" then "say \(.say | gsub("\n"; " "))" else empty end),
    (.join[] | "join \(.)"),
    (if .defect then "defect" else empty end),
    (.fire[] | "fire \(.)")' 2>/dev/null || { echo "error the answer was not the expected JSON"; exit 4; }
