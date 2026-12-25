# The screensavers the website has, into build/savers/ (update/site.py and update.nap take them from there). Needs sjasmplus,
# and napp/build/maze, plasma, stars, mandel, life, pipes, mystify, toasters, fishtank, ball, fireworks, solids, lava and snowfall built (build.sh). DigiRain is Erik E. Johnson's (digirain/LICENSE.txt).
set -e
cd "$(dirname "$0")"; OUT=$PWD/../build/savers
mkdir -p "$OUT"
cd digirain
sjasmplus --nologo --msg=err -DSAVER --syntax=ab DigiRain.asm --raw="$OUT/DigiRain by eej.nabu"
sjasmplus --nologo --msg=err -DSAVER -DPURPLE --syntax=ab DigiRain.asm --raw="$OUT/DigiRain purple.nabu"
# Its licence, with the fonts' (MIT) and the random routine's credit, as their sources have them.
{ cat LICENSE.txt; printf '\n\nThe fonts:\n\n'; sed -n '1,/^SOFTWARE\./p' rainfont.asm; printf '\nThe random routine:\n\n'; sed -n '1,8p' random.asm; } | tr -d '\r' > "$OUT/DigiRain-LICENSE.txt"
cp ../../build/maze/maze.nap ../../build/plasma/plasma.nap ../../build/stars/stars.nap "$OUT/"
for n in mandel life pipes mystify toasters fishtank ball fireworks solids lava snowfall flytext bounce city storm worms kaleido spiro tunnel mountain fire clock planets ants train cube globe; do cp ../../build/$n/$n.nap "$OUT/"; done
ls -l "$OUT"
