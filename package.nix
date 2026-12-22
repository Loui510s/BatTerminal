{ lib, stdenv, raylib, makeDesktopItem, copyDesktopItems, src }:

stdenv.mkDerivation {
  pname = "batterminal";
  version = "0.1";
  inherit src;

  nativeBuildInputs = [ copyDesktopItems ];
  buildInputs = [ raylib ];

  buildPhase = ''
    runHook preBuild
    make        # or your exact build command, e.g. $CC -O2 src/*.c -lraylib -lm -o batterminal
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 batterminal $out/bin/batterminal
    # if you load fonts/assets from files:
    # mkdir -p $out/share/batterminal && cp -r assets $out/share/batterminal/
    runHook postInstall
  '';

  desktopItems = [
    (makeDesktopItem {
      name = "batterminal";
      desktopName = "BatTerminal";
      exec = "batterminal";
      icon = "utilities-terminal";   # swap for your own icon later
      comment = "Lou510s's terminal";
      categories = [ "System" "TerminalEmulator" ];
    })
  ];
}
