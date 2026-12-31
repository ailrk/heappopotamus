{
  description = "heappopotamus - a program's heap as a lopan map";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      # Linux only: the tap is an LD_PRELOAD library, the rest reads /proc
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
      # the version, in one place: VERSION
      number = nixpkgs.lib.removeSuffix "\n" (builtins.readFile ./VERSION);
      # Between releases it is said with the commit (tools/version.sh). A flake doesn't see the tags, so the
      # changelog tells: at a release nothing stands under "Unreleased"
      released = nixpkgs.lib.hasInfix "## Unreleased\n\n## ${number}\n" (builtins.readFile ./CHANGELOG.md);
      commit = self.shortRev or self.dirtyShortRev or "";
      version = if released || commit == "" then number else "${number}+${commit}";
    in
    {
      packages = forAll (pkgs: rec {
        heappopotamus = pkgs.clangStdenv.mkDerivation {
          pname = "heappopotamus";
          inherit version;
          HEAPPOPOTAMUS_VERSION = version;
          src = pkgs.lib.cleanSource ./.;
          nativeBuildInputs = [ pkgs.just pkgs.pkg-config ];
          buildInputs = [ pkgs.libbpf pkgs.elfutils pkgs.zlib pkgs.zstd ];
          # the probes (src/heap_bpf.bpf.c): clang without nix's wrapper, which adds flags BPF cannot take
          BPF_CC = "${pkgs.llvmPackages.clang-unwrapped}/bin/clang";
          BPF_CFLAGS = "-I${pkgs.libbpf}/include -I${pkgs.linuxHeaders}/include";
          buildPhase = ''
            runHook preBuild
            just cc=$CC build
            runHook postBuild
          '';
          doCheck = false; # (who installs it runs no tests: they are checks.SYSTEM.tests)
          installPhase = ''
            install -Dm755 dist/heappopotamus $out/bin/heappopotamus
            install -Dm755 dist/libheappopotamus.so $out/lib/libheappopotamus.so
            install -Dm755 -t $out/libexec/heappopotamus helpers/*
            install -Dm755 -t $out/lib/heappopotamus/runtimes dist/runtimes/*.so
            install -Dm755 -t $out/lib/heappopotamus/runtimes/lang dist/runtimes/lang/*.so
            install -Dm644 -t $out/include/heappopotamus src/*.h
          '';
          # the names stay (the tap's stacks need them); the debugging records go, and with them
          # their paths into the compiler, which made an install fetch clang and all it needs
          stripDebugList = [ "bin" "lib" ];
          meta.mainProgram = "heappopotamus";
        };
        default = heappopotamus;
      });

      # the same package, and the tests run on it
      checks = forAll (pkgs: {
        tests = self.packages.${pkgs.stdenv.hostPlatform.system}.heappopotamus.overrideAttrs {
          doCheck = true;
          nativeCheckInputs = [ pkgs.python3 pkgs.util-linux ]; # (most of them are written in it; setsid)
          checkPhase = "sh tests/run.sh dist";
        };
      });

      devShells = forAll (pkgs: {
        default = pkgs.mkShell.override { stdenv = pkgs.clangStdenv; } {
          packages = [ pkgs.just pkgs.clang-tools pkgs.gdb pkgs.python3 pkgs.pkg-config pkgs.bpftools pkgs.dwz ];
          buildInputs = [ pkgs.libbpf pkgs.elfutils pkgs.zlib pkgs.zstd ];
          BPF_CC = "${pkgs.llvmPackages.clang-unwrapped}/bin/clang";
          BPF_CFLAGS = "-I${pkgs.libbpf}/include -I${pkgs.linuxHeaders}/include";
          # other allocators, for the tests (run with probes: `just caps`)
          HEAPPOPOTAMUS_TEST_MIMALLOC = "${pkgs.mimalloc}/lib/libmimalloc.so";
          HEAPPOPOTAMUS_TEST_JEMALLOC = "${pkgs.jemalloc}/lib/libjemalloc.so.2";
        };
      });
    };
}
