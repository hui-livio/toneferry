#!/usr/bin/env bash
# Download real audio samples and add lyrics only to the matching recording.
# No audio is synthesized. Downloaded audio URLs are checked with ffprobe.
# Usage: chmod +x download-audio-test-dataset.sh && ./download-audio-test-dataset.sh

set -Eeuo pipefail
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="${HOME}/Music/real-audio-test-dataset"
UA="Mozilla/5.0 AudioPlayerTestDataset/1.0"

for cmd in curl ffprobe ffmpeg python sha256sum; do
  command -v "$cmd" >/dev/null 2>&1 || {
    echo "Missing $cmd. Install: sudo pacman -S --needed curl ffmpeg python" >&2
    exit 1
  }
done

python "$SCRIPT_DIR/audio_test_cases.py" --check-encoders

mkdir -p "$ROOT"/audio/{mp3,aac,m4a,flac,wav,ogg,opus,other} \
  "$ROOT"/metadata "$ROOT"/logs
LOG="$ROOT/logs/download.log"
: > "$LOG"

log() { printf '[%s] %s\n' "$(date '+%F %T')" "$*" | tee -a "$LOG"; }

revision=aa7b0c6cf32994c106ae517a08134c28a96ff5b2
upstream="https://raw.githubusercontent.com/ietf-wg-cellar/flac-test-files/$revision"
manifest="$ROOT/metadata/verified-sources.tsv"
printf 'FILE\tSHA256\tURL\tLICENSE\n' > "$manifest"
failed=0
verified_fetch() {
  local url="$1" path="$2" hash="$3" dest="$ROOT/$2"
  printf '%s\t%s\t%s\t%s\n' "$path" "$hash" "$url" "${4:-CC0-1.0}" >> "$manifest"
  if [[ -e "$dest" || -L "$dest" ]]; then
    if [[ -f "$dest" && "$(sha256sum < "$dest")" == "$hash  -" ]]; then return 0; fi
    log "Checksum mismatch, preserving existing $path"
    return 1
  fi
  mkdir -p "$(dirname "$dest")" || return 1
  local tmp
  tmp="$(mktemp "$dest.XXXXXX")" || return 1
  if curl -fsSL --retry 3 --retry-all-errors --connect-timeout 20 --max-time 180 \
      --user-agent "$UA" "$url" -o "$tmp" && [[ "$(sha256sum < "$tmp")" == "$hash  -" ]]; then
    mv "$tmp" "$dest" || return 1
    log "OK $path"
    return 0
  fi
  rm -f "$tmp"
  log "Download or checksum failed for $path"
  return 1
}

declare -a DOWNLOADS=(
  "https://filesamples.com/samples/audio/mp3/sample3.mp3|audio/mp3/filesamples-sample3.mp3|9a27c32bd80a0ab73dc5d4a3dfb655b78232508b1c60978d03ccfcdc28288c24"
  "https://filesamples.com/samples/audio/mp3/sample1.mp3|audio/mp3/filesamples-sample1.mp3|847f2d4ed5e6fb20463416396c021e8387442690ebb1df99e7b7c7b3bff277db"
  "https://filesamples.com/samples/audio/aac/sample1.aac|audio/aac/filesamples-sample1.aac|3d198dd8cc139a072a4ee39a6443d3e194a14f9c9f16e2a32569d4985a47edbb"
  "https://filesamples.com/samples/audio/flac/sample1.flac|audio/flac/filesamples-sample1.flac|2865c70c0637ac4eac9e59c102ab87852eb988dfb4f4c0a72153134de8768f7a"
  "https://filesamples.com/samples/audio/wav/sample1.wav|audio/wav/filesamples-sample1.wav|e4ea9a83f4c3065b579fc903c4d7aa35a1964665eddf712d7a2d6e0a4e580850"
  "https://filesamples.com/samples/audio/ogg/sample1.ogg|audio/ogg/filesamples-sample1.ogg|72866f49a8d8662513aac840f3200e09d522bd0ed32df09fe9f63ddba8d17e77"
  "https://filesamples.com/samples/audio/opus/sample1.opus|audio/opus/filesamples-sample1.opus|e573982a0f68fa98144cfcc04024fd05ed05713746205cd500e37c2b6dbd0557"
  "https://samplelib.com/lib/preview/mp3/sample-3s.mp3|audio/mp3/samplelib-3s.mp3|0244590f2b4bcb62352b574e78bea940e8d89cfa69823b5208ef4c43e0abcb44"
  "https://samplelib.com/lib/preview/mp3/sample-6s.mp3|audio/mp3/samplelib-6s.mp3|ccc7f50e7adc3625d978a483766fe40e5c7e6a74ce8d992cf13b6cf3cd0e706f"
  "https://samplelib.com/lib/preview/aac/sample-3s.aac|audio/aac/samplelib-3s.aac|c3becfb1b9a3c6b2aeb64c26ec8e5c62c564fb999416d91b8dc2d5e17db401ec"
  "https://samplelib.com/lib/preview/aac/sample-6s.aac|audio/aac/samplelib-6s.aac|fcdbb2ae7c13c9841b4f9b29965f1ebb8c4e5833733d766f14fcca600ce845c2"
  "https://samplelib.com/lib/preview/wav/sample-3s.wav|audio/wav/samplelib-3s.wav|b3726eac5c9612ea20e245314812575bf9df5fb6b8024b80c7cfe9033452bb2b"
  "https://samplelib.com/lib/preview/wav/sample-6s.wav|audio/wav/samplelib-6s.wav|dff36235dbd15a5e8ba52141cf31e0fd5687a3c7a10acf2af5db5ae6b3988bdf"
  "https://samplelib.com/lib/preview/flac/sample-3s.flac|audio/flac/samplelib-3s.flac|97291ff6c1da67e4acbe6b9c795236ef31f17dd9288981f9b045240de3092666"
  "https://samplelib.com/lib/preview/flac/sample-6s.flac|audio/flac/samplelib-6s.flac|1734d8b25fd21e3abd854904263d1e4631b26facf0e9f458239ede70a4e60fe6"
)

log "Downloading public audio samples to $ROOT"
for item in "${DOWNLOADS[@]}"; do
  IFS='|' read -r url path hash <<< "$item"
  verified_fetch "$url" "$path" "$hash" "Public sample; see upstream" || failed=1
done

# Only verified inputs may enable their dependent transcodes.
inputs=()
while read -r hash group name; do
  case "$group" in
    subset) folder=audio/flac/cellar ;;
    faulty) folder=edge_cases/faulty ;;
    docs) folder=metadata/cellar ;;
  esac
  if [[ "$name" == README.txt ]]; then folder="metadata/cellar/$group"; fi
  remote="${group}/${name// /%20}"
  if verified_fetch "$upstream/${remote#docs/}" "$folder/$name" "$hash"; then
    if [[ "$group" == subset && "$name" == "41 - "* ]]; then inputs+=(surround); fi
  else
    failed=1
  fi
done <<'CELLAR'
a2010f343487d3f7618affe54f789f5487602331c0a8d03f49e9a7c547cf0499 docs LICENSE.txt
cf37fb5c7b3bff2404cb1dfb4b37e8057b5bcba622be14952675c1f523ac3c1d docs README.txt
6d3258785ae23fe90958a7bd8eab8443d07d28f456b5d49b908772fa2f803a22 faulty 03 - wrong bit depth.flac
53aed5e7fde7a652b82ba06a8382b2612b02ebbde7b0d2016276644d17cc76cd faulty 06 - missing streaminfo metadata block.flac
c79b0514a61634035a5653c5493797bbd1fcc78982116e4d429630e9e462d29b faulty 10 - invalid vorbis comment metadata block.flac
3ff789bbc85d21cf651ac88657b81cee822352186d79d0675f4f7aca23ae34ad faulty README.txt
62322a5c7821081bae99cc1a3f398f177a17cf9312131a5fbcfcc2ee38539346 subset 28 - high resolution audio, default settings.flac
4833aafc6a7d652bac05de6d304d3e63cc419a731df995b146d91294062bbcd0 subset 33 - samplerate 192kHz.flac
8d8c0526b7823099974a348a6ae80eff9c7eeb4be4e3da270e8e2e9e45d74b3c subset 37 - 20 bit per sample.flac
c12650fda54a384abf017d4b931491de043eaa7a815ae74c7a9b49d4087d6193 subset 41 - 6 channels (5.1).flac
9c39ff436f316b3a8e72200c8f38af2d9ef15418c25be555aa621d0c793a6254 subset 43 - 8 channels (7.1).flac
1f04f237d74836104993a8072d4223e84a5d3bd76fbc44555c221c7e69a23594 subset 50 - Extremely large PICTURE.flac
5cebe7a3710cf8924bd2913854e9ca60b4cd53cfee5a3af0c3c73fddc1888963 subset 56 - JPG PICTURE.flac
c6abff7f8bb63c2821bd21dd9052c543f10ba0be878e83cb419c248f14f72697 subset 57 - PNG PICTURE.flac
7c2b1a963a665847167a7275f9924f65baeb85c21726c218f61bf3f803f301c8 subset 58 - GIF PICTURE.flac
20539fbbd6ae28cea2b2182a4c60c6c70cbb710a136199fc83200c4e5fa00b1c subset 60 - mono audio.flac
46b8983cbd8884a61b77b4eb8f887dd79bd08a58aa0b7c72600f162651e92011 subset README.txt
CELLAR

aria="https://upload.wikimedia.org/wikipedia/commons/e/e6/Kimiko_Ishizaka_-_01_-_Aria.ogg"
if verified_fetch "$aria" audio/ogg/aria.ogg c6b232e71e0c2a615c74ad119692db7f618173bc1c5452e0c6d4875990634d14; then
  inputs+=(piano)
else
  failed=1
fi

# Separate format probes from music intended for listening.
verified_fetch "https://samples.ffmpeg.org/monkeyaudio/sh3.ape" audio/ape/sh3.ape \
  9b8e89b81a87001648d58dc9ef440a5b9b8c214a4df07bd22776da1ff6e32004 "FFmpeg sample; license unspecified" || failed=1
mutagen="https://raw.githubusercontent.com/quodlibet/mutagen/48b3463d0ed70ba2b797ac9cc83983066ecf076a/tests/data"
while read -r ext hash; do
  name="5644800-2ch-s01-silence.$ext"
  verified_fetch "$mutagen/$name" "probes/$name" "$hash" "Mutagen test data; see upstream" || failed=1
done <<'DSD'
dff 88810b5dfe77c47d7e4f9609e22a4164f6241d36caded026254081678a19b63a
dsf da87606943c5c07bde270ac1a3b74727c21a9e64729dad052be1d56249b418cc
DSD

# Public-domain first verse, timed to Amy Broadbent's solo recording.
# The flag is test artwork, not an original album cover.
recording='https://upload.wikimedia.org/wikipedia/commons/4/4d/%22The_Star-Spangled_Banner%22_-_Solo_vocalist_-_U.S._Navy_Band.oga'
art='https://flagcdn.com/w640/us.png'
if verified_fetch "$recording" sources/song.oga \
    054e03b423228c698ee67dfbf73e8209286d54004db2035710b5126eda0a2e91 "Public domain"; then
  inputs+=(song)
else
  failed=1
fi
if verified_fetch "$art" sources/cover.png \
    1fc516cb03c8b4739a7d3cd5b5809116fe9c3b8478e42b6891d4c1d1fd30683c "FlagCDN; see upstream"; then
  inputs+=(art)
else
  failed=1
fi

cat > "$ROOT/README.txt" <<EOF_INFO
Pinned sources and checksums are listed in metadata/verified-sources.tsv.
FLAC decoder testbench by Martijn van Beurden, see metadata/cellar for license and notes.
Sample 33 is upsampled. Intentionally invalid files are isolated under edge_cases/faulty.
Kimiko Ishizaka, Open Goldberg Variations, Aria (CC0). The FLAC copy is transcoded from Vorbis.
See metadata/songs.html for the local catalog. scenarios/ contains transcoded test cases.
Only star-spangled-banner.* has matched lyrics. probes/ contains short silent DSD fixtures.
Source (Opus, transcoded for format testing): $recording
Test artwork: $art
EOF_INFO

python "$SCRIPT_DIR/audio_test_cases.py" "$ROOT" "${inputs[@]}" 2>&1 | tee -a "$LOG"
REPORT="$ROOT/metadata/audio-report.tsv"
python "$SCRIPT_DIR/audio_test_catalog.py" "$ROOT" || failed=1
echo "Song catalog: $ROOT/metadata/songs.html"
find "$ROOT" -type f ! -path "$ROOT/logs/*" ! -name SHA256SUMS \
  -print0 | sort -z | xargs -0 -r sha256sum > "$ROOT/metadata/SHA256SUMS"

printf '\nDataset summary.\nDirectory: %s\nAudio files (including scenarios and probes): %s\nLRC files: %s\nSize: %s\nReport: %s\nLog: %s\n' \
  "$ROOT" \
  "$(($(wc -l < "$ROOT/metadata/songs.tsv") - 1))" \
  "$(find "$ROOT" -type f -name '*.lrc' | wc -l)" \
  "$(du -sh "$ROOT" | awk '{print $1}')" \
  "$REPORT" "$LOG"

if (( failed )); then
  log "INCOMPLETE: check download errors and rejected files above."
  exit 1
fi
