let 
  pkgs = import <nixpkgs> {};
in pkgs.mkShell {
  buildInputs = [
    pkgs.e2fsprogs
  ];

  packages = [
    (pkgs.python3.withPackages (python-pkgs: with python-pkgs; [
      setuptools
      uv
    ]))
  ];
}

