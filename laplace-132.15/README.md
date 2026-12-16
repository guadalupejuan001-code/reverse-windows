# Laplace con 16 carriles en REVERSE Windows 132.15

**[Guía de continuación para Claude](../CLAUDE.md)** · [Resultados de Windows 10](LEEME.md) · [Código y reconstrucción](INTEGRACION.md) · [Diagnóstico](DIAGNOSTICO.md) · [Pruebas](PRUEBAS.md)

Esta carpeta contiene las fuentes completas de [Prime](Prime/), las fuentes de [Mundo X y los componentes que usa el banco](componentes/), la prueba independiente inicial en [prototipo](prototipo/), las [diferencias entre control y candidata](parches/) y las [mediciones originales](iso/). El prototipo es el antecedente del cambio integrado.

Para obtener la rama y comprobar los 16 carriles en Linux se pueden ejecutar estos comandos.

```bash
git clone --depth 1 --branch laplace/132.15-carriles-16 https://github.com/guadalupejuan001-code/reverse-windows.git
cd reverse-windows/laplace-132.15
sha256sum -c SHA256SUMS --quiet
python3 -B preparar.py --solo-banco
bash bench/unit.sh borde "$PWD/bench/borde.cpp"
```

Para preparar el proyecto con los cuatro repositorios de dependencias y verificar los SHA de la revisión probada, usar `python3 -B preparar.py --destino trabajo-completo`. No hace falta descargar el ZIP de un chat anterior. Se excluyeron la ISO, los discos de ejecución y los datos privados del teléfono.
