#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$PWD/.venv/bin:$PATH"
source upstream/esp-idf/export.sh >/dev/null
case "$1" in
  dry) idf.py -B build-dry -DBENCH_RF=OFF build ;;
  rf) idf.py -B build-rf -DBENCH_RF=ON build ;;
  bridge-dry) idf.py -B build-bridge-dry -DBENCH_RF=OFF -DBRIDGE=ON build ;;
  bridge-rf) idf.py -B build-bridge-rf -DBENCH_RF=ON -DBRIDGE=ON build ;;
  soak) idf.py -B build-soak -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON -DBENCH_ENDURANCE=ON -DBENCH_SOAK=ON build ;;
  endurance) idf.py -B build-endurance -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON -DBENCH_ENDURANCE=ON build ;;
  profile) idf.py -B build-profile -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON build ;;
  *) echo "Use dry, rf, bridge-dry, bridge-rf or profile or endurance or soak" >&2; exit 2 ;;
esac
