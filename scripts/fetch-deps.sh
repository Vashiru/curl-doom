#!/usr/bin/env bash
# Fetch the third-party sources at the commits this project was built and
# measured with. doom1.wad is not fetched: put the shareware v1.9 IWAD at
# wad/doom1.wad (md5 f0cefca49926d00903cf57551d901abe).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
mkdir -p third_party
fetch() {  # url dir commit
  if [[ ! -d "third_party/$2" ]]; then git clone -q "$1" "third_party/$2"; fi
  git -C "third_party/$2" -c advice.detachedHead=false checkout -q "$3"
}
fetch https://github.com/ozkl/doomgeneric.git doomgeneric e257a09527062bfb986b6e5e0780839b6cbd5b71
fetch https://github.com/riscv-software-src/riscv-tests.git riscv-tests 1b3f8bd665d79e5985753a558dae4e3718e2edc8
git -C third_party/riscv-tests submodule update --init -q env
if [[ -f wad/doom1.wad ]]; then
  sum=$(md5sum wad/doom1.wad | cut -c1-32)
  [[ $sum == f0cefca49926d00903cf57551d901abe ]] || echo "warning: wad/doom1.wad md5 is $sum, not shareware v1.9" >&2
else
  echo "note: put doom1.wad (shareware v1.9) at wad/doom1.wad" >&2
fi
