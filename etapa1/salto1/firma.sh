# Se carga con "source" antes de compilar una APK.
# 1) Llave fija en secretos (ALPHA_KEYSTORE_B64 + ALPHA_KEYSTORE_PASSWORD).
# 2) Llave fija del repositorio (etapa1/terminalx/firma) con ALPHA_KEYSTORE_PASSWORD.
# 3) Sin secretos: llave desechable del runner (para actualizar habrá que desinstalar).
mkdir -p "$RUNNER_TEMP/firma"
export QRAM_KEYSTORE="$RUNNER_TEMP/firma/alpha.p12" QRAM_KEY_ALIAS=alpha
if [ -n "${ALPHA_KEYSTORE_B64:-}" ] && [ -n "${ALPHA_KEYSTORE_PASSWORD:-}" ]; then
  printf '%s' "$ALPHA_KEYSTORE_B64" | base64 -d > "$QRAM_KEYSTORE"
  export QRAM_SIGNING_PASSWORD="$ALPHA_KEYSTORE_PASSWORD"
  echo "FIRMA fija (secretos)" | tee -a "$GITHUB_STEP_SUMMARY"
elif [ -n "${ALPHA_KEYSTORE_PASSWORD:-}" ] && [ -f "$GITHUB_WORKSPACE/etapa1/terminalx/firma/terminal-x.p12" ]; then
  cp "$GITHUB_WORKSPACE/etapa1/terminalx/firma/terminal-x.p12" "$QRAM_KEYSTORE"
  export QRAM_SIGNING_PASSWORD="$ALPHA_KEYSTORE_PASSWORD"
  echo "FIRMA fija (repositorio)" | tee -a "$GITHUB_STEP_SUMMARY"
else
  QRAM_SIGNING_PASSWORD=$(python3 -c 'import secrets; print(secrets.token_urlsafe(24))')
  export QRAM_SIGNING_PASSWORD
  keytool -genkeypair -noprompt -storetype PKCS12 -keystore "$QRAM_KEYSTORE" -alias "$QRAM_KEY_ALIAS" \
    -dname 'CN=Windows Reverse Salto 1' -keyalg RSA -keysize 3072 -validity 3650 \
    -storepass:env QRAM_SIGNING_PASSWORD -keypass:env QRAM_SIGNING_PASSWORD
  echo "FIRMA desechable del runner" | tee -a "$GITHUB_STEP_SUMMARY"
fi
