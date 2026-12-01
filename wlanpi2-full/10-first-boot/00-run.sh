#!/bin/bash -e

# Setup first boot script
echo "Copying first-boot.sh ..."
copy_overlay /usr/bin/first-boot.sh -o root -g root -m 755

echo "Copying wlanpi-first-boot service file ..."
copy_overlay /lib/systemd/system/wlanpi-first-boot.service -o root -g root -m 644

echo "Enabling wlanpi-first-boot service ..."
on_chroot <<CHEOF
	systemctl enable wlanpi-first-boot
CHEOF

echo "Building front panel first boot screen ..."
copy_overlay /usr/lib/wlanpi-first-boot-splash/first-boot-splash.c -o root -g root -m 644
copy_overlay /usr/lib/wlanpi-first-boot-splash/first-boot-splash.png -o root -g root -m 644
copy_overlay /lib/systemd/system/wlanpi-first-boot-splash.service -o root -g root -m 644
on_chroot <<'CHEOF'
	cd /usr/lib/wlanpi-first-boot-splash
	gcc -O2 -Wall -Werror -o first-boot-splash first-boot-splash.c
	python3 - <<'PY'
from PIL import Image

image = Image.open("first-boot-splash.png").convert("RGB")
assert image.size == (128, 128), image.size
rgb = image.tobytes()
frame = bytearray()
for i in range(0, len(rgb), 3):
    r, g, b = rgb[i : i + 3]
    frame += bytes(((r & 0xF8) | (g >> 5), ((g << 3) & 0xE0) | (b >> 3)))
with open("first-boot-splash.rgb565", "wb") as f:
    f.write(frame)
PY
	rm first-boot-splash.c first-boot-splash.png
	systemctl enable wlanpi-first-boot-splash
CHEOF


