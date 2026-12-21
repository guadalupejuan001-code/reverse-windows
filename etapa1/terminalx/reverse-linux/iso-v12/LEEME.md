# Reverse D Linux v12

La v11 más:

- Las DLL del cartero DirectX Mundo X v3 en `/usr/share/reverse/mundox-dx/` (se compilan con
  `Prime/src/puente/mundox_dx/construir-todo.sh`, salen en `wine/`).
- Las pruebas `dx9`, `dx11` y `dx12` del invitado en `pruebas-directx/` de la ISO (salen en `invitado/`).
- `raiz-cambios/`: lo que cambió dentro de la raíz (systemd-logind con 10 min para arrancar).

`armar-v12.sh` arma la ISO a partir de la raíz y de la base de la ISO. Esas dos no van en git (pesan
varios GB). La ISO final pesa 1,1 GB. Su suma está en `reverse-d-linux-v12.iso.sha256`.

El traspaso completo (máquina, ISO, APK y cómo entender "Mundo X") está en
`docs/TRASPASO-MAQUINA-FRANKY-MUNDOX.md`.
