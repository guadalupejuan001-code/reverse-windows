# Sourced before an APK build. With the repository secret ALPHA_KEYSTORE_PASSWORD
# the APK is signed with the fixed key (etapa1/terminalx/firma), so later builds
# install over it and keep the virtual disk. Without it, the runner's test key.
if [ -n "${ALPHA_KEYSTORE_PASSWORD:-}" ]; then
  export QRAM_KEYSTORE="$GITHUB_WORKSPACE/carriles-src/etapa1/terminalx/firma/terminal-x.p12"
  export QRAM_KEY_ALIAS=alpha QRAM_SIGNING_PASSWORD="$ALPHA_KEYSTORE_PASSWORD"
  echo "FIRMA fija" | tee -a "$GITHUB_STEP_SUMMARY"
else
  echo "FIRMA de prueba del runner: hay que desinstalar la versión anterior" | tee -a "$GITHUB_STEP_SUMMARY"
fi
