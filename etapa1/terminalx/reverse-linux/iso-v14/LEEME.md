# Reverse D Linux v14 · cada página conserva su origen

El mismo sistema que la v13. Cambia el formato en que viaja dentro de la ISO: una imagen ext4 de solo
lectura con bloques de 4096 (`ubuntu/rootfs.ext4`), montada directo desde la ISO con lectura directa.

Por qué: con squashfs (v13) Linux leía bloques grandes y copiaba cada página a su sitio; la copia hacía
que la página dejara de ser una cita de la ISO. Con ext4 cada página de cada archivo es, tal cual, un
pedazo de la ISO, y la máquina sabe de qué byte de la ISO viene (`MemoryFabric::page_origin`). Eso es lo
que mundoX86 necesita para ir por origen a código ya traducido.

Medido en el servidor: tramos de programas con origen conocido, v13 0 %, v14 57 %. Arranque y carga de
prueba exactos (39 archivos, md5 `d9989a46aa76cafe44ed061f08e02c7c`); verificación de la ISO 63 s.

La ISO pesa 3,6 GB y tiene que seguir en el teléfono. Sin instalación, como la v13.
`armar-v14.sh` la arma (necesita la raíz y la base, que no van en git).
