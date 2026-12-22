#!/bin/bash
# Builds MacTouchAgent.app (menu bar app) and the mac-touch-agent command line tool.
#
# Works with the Command Line Tools alone (xcode-select --install); a full Xcode is not needed.
# `swift test` is separate (--test) because XCTest ships with Xcode, not with the Command Line
# Tools.
#
#   ./build-app.sh              release build -> build/MacTouchAgent.app (ad-hoc signed)
#                               and build/mac-touch-agent
#   ./build-app.sh --test       run `swift test` first, then build
#   ./build-app.sh --install    also copy the app to /Applications (or ~/Applications)
#   SIGN_IDENTITY="Apple Development: Name (TEAMID)" ./build-app.sh
#                               sign with your own certificate instead of ad-hoc ("-")
set -euo pipefail

cd "$(dirname "$0")"
VERSION="2.0.0"
BUNDLE_ID="${BUNDLE_ID:-local.myairplayreceiver.MacTouchAgent}"
SIGN_IDENTITY="${SIGN_IDENTITY:--}"
OUT="build"
APP="$OUT/MacTouchAgent.app"

run_tests=0
install=0
for arg in "$@"; do
  case "$arg" in
    --test) run_tests=1 ;;
    --install) install=1 ;;
    -h|--help)
      sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
      exit 0 ;;
    *) echo "unknown option: $arg (see --help)" >&2; exit 2 ;;
  esac
done

if ! command -v swift >/dev/null 2>&1; then
  echo "swift not found. Install the Command Line Tools: xcode-select --install" >&2
  exit 1
fi

has_xcode=0
dev_dir="$(xcode-select -p 2>/dev/null || true)"
if [[ "$dev_dir" == *.app/Contents/Developer ]] && xcodebuild -version >/dev/null 2>&1; then has_xcode=1; fi

if (( run_tests )); then
  echo "==> swift test"
  if ! swift test; then
    if (( ! has_xcode )); then
      echo "" >&2
      echo "swift test failed. XCTest comes with Xcode; with only the Command Line Tools ($dev_dir)" >&2
      echo "the tests may not build. Install Xcode (and: sudo xcode-select -s /Applications/Xcode.app)," >&2
      echo "or build without --test." >&2
    fi
    exit 1
  fi
elif (( has_xcode )); then
  echo "(Xcode found: ./build-app.sh --test also runs the unit tests)"
fi

echo "==> swift build -c release"
swift build -c release
BIN="$(swift build -c release --show-bin-path)"

echo "==> $APP"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BIN/MacTouchAgent" "$APP/Contents/MacOS/MacTouchAgent"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@BUNDLE_ID@/$BUNDLE_ID/g" app/Info.plist.in > "$APP/Contents/Info.plist"
printf 'APPL????' > "$APP/Contents/PkgInfo"
plutil -lint "$APP/Contents/Info.plist" >/dev/null
cp "$BIN/mac-touch-agent" "$OUT/mac-touch-agent"

echo "==> codesign (${SIGN_IDENTITY})"
xattr -cr "$APP" 2>/dev/null || true
codesign --force --sign "$SIGN_IDENTITY" --identifier "$BUNDLE_ID" "$APP"
codesign --verify --strict "$APP"
codesign --force --sign "$SIGN_IDENTITY" "$OUT/mac-touch-agent"

if (( install )); then
  dest="/Applications"
  [[ -w "$dest" ]] || dest="$HOME/Applications"
  mkdir -p "$dest"
  if pgrep -xq MacTouchAgent; then
    echo "MacTouchAgent is running: quit it from the menu bar first, then run --install again." >&2
    exit 1
  fi
  rm -rf "$dest/MacTouchAgent.app"
  ditto "$APP" "$dest/MacTouchAgent.app"
  APP="$dest/MacTouchAgent.app"
  echo "Installed: $APP"
fi

echo ""
echo "OK: $APP (version $VERSION, $BUNDLE_ID)"
echo "    $OUT/mac-touch-agent (command line agent)"
echo "Open it with: open \"$APP\""
if [[ "$SIGN_IDENTITY" == "-" ]]; then
  echo "Note: ad-hoc signed. After a rebuild macOS may treat it as a new app: if clicks stop working,"
  echo "      remove MacTouchAgent in System Settings > Privacy & Security > Accessibility and turn it on again."
fi
