#!/bin/bash
# Keep the bootloader, partition table and app separate so write-flash
# preserves data sectors in the gaps. Use only from the same IDF builds.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build-images
for variant in bridge-dry bridge-rf rx rx4; do
    image=s3link.bin
    if [[ $variant == rx* ]]; then image=esp_sdr.bin; fi
    (cd "build-$variant" && COPYFILE_DISABLE=1 tar -czf "../build-images/$variant.tar.gz" \
        flash_args bootloader/bootloader.bin partition_table/partition-table.bin "$image")
done
(cd build-images && shasum -a 256 ./*.tar.gz >SHA256SUMS)
