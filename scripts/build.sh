#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$PWD/.venv/bin:$PATH"
source upstream/esp-idf/export.sh >/dev/null
case "$1" in
  module-dry|module-rf|module-check-dry|module-check-rf)
    rf=OFF check=OFF reply=OFF
    [[ $1 == *-rf ]] && rf=ON
    if [[ $1 == module-check-* ]]; then
        [[ $# == 1 ]] || { echo "Loopback uses fixed UID 12345679" >&2; exit 2; }
        check=ON
        uid=12345679
    else
        if [[ $# != 2 && !( $# == 3 && $1 == module-rf && $3 == --return ) ]]; then
            echo "Use $0 $1 UID_SUFFIX|--phrase [--return (verified RF wiring only)]" >&2
            exit 2
        fi
        uid=$(python3 scripts/module_uid.py "$2")
        [[ $# == 3 ]] && reply=ON
    fi
    idf.py -B "build-$1" -DBENCH_MODULE=ON -DBRIDGE=ON -DBENCH_RF="$rf" \
      -DMODULE_UID="$uid" -DMODULE_CHECK="$check" -DMODULE_RETURN="$reply" build ;;
  dry) idf.py -B build-dry -DBENCH_RF=OFF build ;;
  rf) idf.py -B build-rf -DBENCH_RF=ON build ;;
  bridge-dry) idf.py -B build-bridge-dry -DBENCH_RF=OFF -DBRIDGE=ON build ;;
  bridge-rf) idf.py -B build-bridge-rf -DBENCH_RF=ON -DBRIDGE=ON build ;;
  soak) idf.py -B build-soak -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON -DBENCH_ENDURANCE=ON -DBENCH_SOAK=ON build ;;
  endurance) idf.py -B build-endurance -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON -DBENCH_ENDURANCE=ON build ;;
  profile) idf.py -B build-profile -DBENCH_RF=ON -DBRIDGE=ON -DBENCH_PROFILE=ON build ;;
  *) echo "Use dry, rf, bridge-dry, bridge-rf, profile, endurance, soak, module[-check]-dry or module[-check]-rf" >&2; exit 2 ;;
esac
