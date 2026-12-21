# Reverse D Linux v12

La v11 más:

- Las DLL del cartero DirectX Mundo X v3 en `/usr/share/reverse/mundox-dx/` (se compilan con
  `Prime/src/puente/mundox_dx/construir-todo.sh`, salen en `wine/`).
- Las pruebas `dx9`, `dx11` y `dx12` del invitado en `pruebas-directx/` de la ISO (salen en `invitado/`).
- `raiz-cambios/`: lo que cambió dentro de la raíz (systemd-logind con 10 min para arrancar).

Probada en la máquina (servidor x86 de 2 núcleos, la tarjeta con lavapipe): Laplace verificó la ISO en
213 s, desempacó el sistema en 846 s (una vez por versión), y en el sistema DX11, DX9 y DX12 dieron 0
píxeles erróneos con las mismas huellas que la v11 (`12c2b360dccf6983`, `609ee31abd4da683`,
`b84e3ab8e0cb5f83`). logind tardó 102 s en arrancar: con los 90 s de antes fallaba, con 10 min ya no.
systemd-networkd sí se pasó de los 90 s en esa misma corrida. Para la próxima ISO,
`raiz-cambios/etc/systemd/system.conf.d/reverse-tiempo.conf` da 10 min a todos los servicios. En la v12:
`systemctl restart systemd-networkd` si no hay red.

`armar-v12.sh` arma la ISO a partir de la raíz y de la base de la ISO. Esas dos no van en git (pesan
varios GB). La ISO final pesa 1,1 GB. Su suma está en `reverse-d-linux-v12.iso.sha256`.

El traspaso completo (máquina, ISO, APK y cómo entender "Mundo X") está en
`docs/TRASPASO-MAQUINA-FRANKY-MUNDOX.md`.
