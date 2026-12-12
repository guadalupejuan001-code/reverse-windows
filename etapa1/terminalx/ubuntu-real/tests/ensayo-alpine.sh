set -e
cd /tmp
chmod +x lp
./lp --laplace
dd if=/bin/busybox of=src bs=65536 count=5
echo TX_BEGIN; cat /proc/uptime
./lp -c src > tx.gz && ./lp -dc tx.gz > tx
cmp src tx
echo TX_LAPLACE; cat /proc/uptime
gzip -c src > control.gz
gzip -dc control.gz > normal
cmp src normal
echo TX_CONTROL; cat /proc/uptime
./lp -dc control.gz > cruz
cmp src cruz
gzip -dc tx.gz > cruz
cmp src cruz
cat tx.gz control.gz > doble.gz
./lp -dc doble.gz > cruz
cat src src > doble
cmp doble cruz
head -c 100 control.gz > trunc.gz
if ./lp -dc trunc.gz > /dev/null; then echo INVALIDA; exit 1; fi
echo TX_PASS
sync
