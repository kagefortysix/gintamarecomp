#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")" && pwd)"
PLAY=0
GAME_DIR=""

for arg in "$@"; do
    case "$arg" in
        --play) PLAY=1 ;;
        *) GAME_DIR="$arg" ;;
    esac
done

if [[ -x "$ROOT/gintama" ]]; then
    # Portable release archive layout
    EXE="$ROOT/gintama"
    OUT_DIR="$ROOT/runtime"
    USER_DIR="$ROOT/user"
    if [[ -d "$ROOT/gpu" ]]; then
        export LD_LIBRARY_PATH="$ROOT/gpu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    fi
else
    # Development repository layout
    EXE="$ROOT/out/gintama"
    OUT_DIR="$ROOT/out/gintama-run"
    USER_DIR="$ROOT/out/gintama-user"
fi

mkdir -p "$OUT_DIR" "$USER_DIR"

if [[ ! -x "$EXE" ]]; then
    echo "Error: $EXE not found. Run 'bash build.sh' first." >&2
    exit 1
fi

export BB_GPU_USER_DIR="$USER_DIR"
export BB_LAYER_MEMORY="${BB_LAYER_MEMORY:-0}"

if [[ "$PLAY" -eq 1 ]]; then
    if [[ -z "$GAME_DIR" && -f "$ROOT/game/eboot.bin" ]]; then
        GAME_DIR="$ROOT/game"
    fi
    if [[ -z "$GAME_DIR" || ! -f "$GAME_DIR/eboot.bin" ]]; then
        echo "Usage: $0 --play /path/to/gintama_dump" >&2
        exit 1
    fi
    MARKER="$OUT_DIR/game_dir.txt"
    PREV="$(cat "$MARKER" 2>/dev/null || true)"
    if [[ "$PREV" != "$GAME_DIR" || ! -f "$OUT_DIR/boot-linked.bin" ]]; then
        python3 "$ROOT/scripts/prepare.py" "$GAME_DIR" --out "$OUT_DIR"
        python3 "$ROOT/scripts/link_modules.py" "$GAME_DIR" --out "$OUT_DIR"
        python3 "$ROOT/scripts/content_profile.py" "$GAME_DIR" --out "$OUT_DIR" --sku full
        printf '%s\n' "$GAME_DIR" > "$MARKER"
    fi
    exec "$EXE" "$OUT_DIR/boot-linked.bin" --play \
        --content-profile "$OUT_DIR/content.bin" \
        --app0 "$GAME_DIR" --user "$USER_DIR" --timeout 0
else
    ARGS=(--launcher --user "$USER_DIR")
    [[ -n "$GAME_DIR" ]] && ARGS+=(--app0 "$GAME_DIR")
    exec "$EXE" "${ARGS[@]}"
fi
