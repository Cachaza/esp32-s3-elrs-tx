#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
scripts/fetch.sh
uv venv --allow-existing --python 3.12 .venv
uv pip install --python .venv/bin/python esptool==5.7.0 pyserial==3.5 cmake==4.5.1 ninja==1.13.2
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$(dirname "$(uv python find --system --no-project 3.12)"):$PATH"
upstream/esp-idf/install.sh esp32s3
