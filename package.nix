{ lib, stdenv, raylib, pkg-config, makeDesktopItem, copyDesktopItems, src }:

stdenv.mkDerivation {
  pname = "batterminal";
  version = "0.1";
  inherit src;

  nativeBuildInputs = [ pkg-config copyDesktopItems ];
  buildInputs = [ raylib ];

  buildPhase = ''
    runHook preBuild
    $CC -Wall -Wextra -O2 terminal.c -o batterminal \
      -DFONT_PATH="\"$out/share/batterminal/overpass-mono-light.otf\"" \
      $(pkg-config --cflags --libs raylib)
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 batterminal $out/bin/batterminal
    install -Dm644 overpass-mono-light.otf $out/share/batterminal/overpass-mono-light.otf
    runHook postInstall
  '';

  desktopItems = [
    (makeDesktopItem {
      name = "batterminal";
      desktopName = "BatTerminal";
      exec = "batterminal";
      icon = "utilities-terminal";
      comment = "Lou510s's terminal";
      categories = [ "System" "TerminalEmulator" ];
    })
  ];
}
