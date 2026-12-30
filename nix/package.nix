{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  makeWrapper,
  librsvg,
  nlohmann_json,
  icu,
  fcitx5,
  qt6,
  wl-clipboard,
  rofi,
  libnotify,
  nix,
  bash,
  withTests ? true,
}:

stdenv.mkDerivation {
  pname = "miniexpand";
  version = lib.removeSuffix "\n" (builtins.readFile ../VERSION);

  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../VERSION
      ../CMakeLists.txt
      ../src
      ../data
      ../tests/test_core.cpp
      ../tests/test_nix_export.cpp
      ../tests/test_state_concurrency.cpp
      ../tests/test_fcitx5_addon.cpp
      ../tests/test_cli.sh
    ];
  };

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    makeWrapper
    librsvg
    qt6.wrapQtAppsHook
  ];

  buildInputs = [
    nlohmann_json
    icu
    fcitx5
    qt6.qtbase
    qt6.qtsvg
    qt6.qtwayland
  ];

  nativeCheckInputs = [
    bash
    nix
  ];

  cmakeFlags = [
    "-DMINIEXPAND_BUILD_FCITX5=ON"
    "-DMINIEXPAND_BUILD_TRAY=ON"
    "-DMINIEXPAND_GENERATE_PNG_ICONS=ON"
    "-DBUILD_TESTING=${if withTests then "ON" else "OFF"}"
  ];

  # Wrap only the Qt tray executable so CLI stays lightweight and Qt env doesn't leak into rofi/wl-copy.
  dontWrapQtApps = true;

  doCheck = withTests;

  checkPhase = ''
    runHook preCheck
    export HOME="$TMPDIR/home"
    export XDG_CACHE_HOME="$TMPDIR/cache"
    mkdir -p "$HOME" "$XDG_CACHE_HOME"
    # Local builds may skip Nix assertions, but packaged builds must run them.
    command -v nix-instantiate
    # Verify all required CTest suites are registered (never pass silently with 0 tests).
    CTEST_LIST="$(ctest -N)"
    echo "$CTEST_LIST"
    for _suite in core_unit nix_export_unit state_concurrency cli_integration fcitx5_addon_integration; do
      if ! echo "$CTEST_LIST" | grep -qw "$_suite"; then
        echo "ERROR: required CTest suite '$_suite' is missing!" >&2
        exit 1
      fi
    done
    ctest --output-on-failure
    runHook postCheck
  '';

  postFixup = ''
    wrapQtApp "$out/bin/miniexpand-tray" \
      --suffix PATH : "${lib.makeBinPath [ wl-clipboard rofi libnotify ]}"
    wrapProgram "$out/bin/miniexpand" \
      --suffix PATH : "${lib.makeBinPath [ wl-clipboard rofi libnotify ]}"
    # Verify Fcitx5 addon artifact and metadata layout.
    test -f "$out/lib/fcitx5/libminiexpand.so"
    test -f "$out/share/fcitx5/addon/miniexpand.conf"
    grep -q '^Library=libminiexpand$' "$out/share/fcitx5/addon/miniexpand.conf"
    grep -q '^Category=Module$' "$out/share/fcitx5/addon/miniexpand.conf"
    # Verify Qt is never linked into the Fcitx5 addon or CLI binary.
    if ldd "$out/lib/fcitx5/libminiexpand.so" | grep -qi 'libQt6'; then
      echo "ERROR: libminiexpand.so must not link against Qt6!" >&2
      exit 1
    fi
    if ldd "$out/bin/.miniexpand-wrapped" 2>/dev/null | grep -qi 'libQt6'; then
      echo "ERROR: miniexpand CLI must not link against Qt6!" >&2
      exit 1
    fi
  '';

  meta = {
    description = "Minimalist native Wayland text expander for Linux and NixOS (Fcitx5 addon + Qt6 tray + CLI)";
    homepage = "https://github.com/dkchw/miniexpand";
    license = lib.licenses.asl20;
    platforms = lib.platforms.linux;
    mainProgram = "miniexpand";
  };
}
