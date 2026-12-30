# LamFlow Homebrew Tap Packaging

This directory documents how Homebrew formulas are generated from official LamFlow GitHub Releases.

Official tap repository: [`lamflow/homebrew-tap`](https://github.com/lamflow/homebrew-tap).

## Installation

```bash
brew tap lamflow/tap
brew install lamflow
# Or with FFmpeg media kernel plugins (mutually exclusive with lamflow):
brew install lamflow-ffmpeg
```

CMake consumers can point directly at the Homebrew-installed SDK:

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH="$(brew --prefix lamflow)/libexec"
```

## Maintainer Formula Generation

From a release's `SHA256SUMS.txt`:

```bash
python3 scripts/generate_homebrew_formula.py \
  --version v0.12.0 \
  --checksums SHA256SUMS.txt \
  --out /path/to/homebrew-tap/Formula/lamflow.rb

python3 scripts/generate_homebrew_formula.py \
  --version v0.12.0 \
  --checksums SHA256SUMS.txt \
  --ffmpeg \
  --out /path/to/homebrew-tap/Formula/lamflow-ffmpeg.rb
```
