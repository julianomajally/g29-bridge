#!/bin/zsh
# Rebuild bin/g29bridge from source.
cd "$(dirname "$0")" || exit 1
mkdir -p logs
export PATH="$PWD/.venv/bin:$PATH"
cmake -S . -B build -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release > logs/configure.log 2>&1 || { tail -20 logs/configure.log; exit 1; }
cmake --build build -j8 --target g29bridge > logs/build.log 2>&1 || { grep -E "error|Undefined" -A4 logs/build.log | head -40; exit 1; }
echo "Built: $PWD/bin/g29bridge"
