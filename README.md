# Reverse Linux · parche Node.js 24

Cambia el Node.js v18 de Ubuntu 24.04 por **Node.js 24.24.0** en Reverse Linux (Edición Linux D Reverse). Es la versión con la que se verificó FRANKY 53 y la que necesita su módulo `observa` (`node:sqlite`).

- [`parche-node24/meter-node24.sh`](parche-node24/meter-node24.sh): lo instala dentro del sistema (rootfs). Se llama desde `armar-reverse.sh`.
- [`parche-node24/parchar-iso.sh`](parche-node24/parchar-iso.sh): toma una ISO ya hecha y saca una nueva con el parche.
- [`parche-node24/LEEME.txt`](parche-node24/LEEME.txt): cómo usarlo, qué hace paso a paso y qué se probó.

Mismo método que la rama `bucanero/navegador-1.0`. `parchar-iso.sh` aplica todos los `meter-*.sh` de su carpeta, así que Bucanero y Node 24 pueden entrar en una sola pasada.
