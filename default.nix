{ pkgs ? import <nixpkgs> { } }:

pkgs.stdenv.mkDerivation {
  pname = "wmtama";
  version = "0.1";

  src = pkgs.lib.cleanSource ./.;

  buildInputs = [ pkgs.libx11 pkgs.libxext ];

  makeFlags = [ "PREFIX=$(out)" ];

  meta = {
    description = "Tamagotchi P1 dockapp based on TamaLIB";
    license = pkgs.lib.licenses.gpl2Plus;
    platforms = pkgs.lib.platforms.linux;
    mainProgram = "wmtama";
  };
}
