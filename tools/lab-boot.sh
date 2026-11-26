#!/bin/sh
set -eu
LC_ALL=C

if [ "$(id -u)" -ne 0 ]; then
	exec doas "$0" "$@"
fi
if [ "$#" -ne 1 ]; then
	echo "usage: $0 install|rollback" >&2
	exit 2
fi
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
loader=/boot/loader.conf
rcconf=/etc/rc.conf
ttys=/etc/ttys
greetd=/usr/local/etc/greetd/config.toml
session=/usr/local/bin/piwm-session
files="$loader $rcconf $ttys $greetd $session /usr/local/bin/piwm"

backup_files() {
	for file in $files; do
		[ ! -f "$file.efidrm-backup" ] || continue
		cp -p "$file" "$file.efidrm-backup"
	done
}

case "$1" in
install)
	if kldstat -m amdgpu >/dev/null 2>&1; then
		echo "refusing: amdgpu is loaded" >&2
		exit 1
	fi
	if [ -e /dev/dri/card0 ] && ! kldstat -m efidrm >/dev/null 2>&1; then
		echo "refusing: another driver owns /dev/dri/card0" >&2
		exit 1
	fi
	for file in $root/kmod/efidrm.ko $root/../piwm/data/piwm-session \
	    /usr/local/bin/piwm /usr/local/etc/rc.d/greetd \
	    /usr/local/etc/rc.d/seatd; do
		if [ ! -f "$file" ]; then
			echo "missing required file: $file" >&2
			exit 1
		fi
	done
	backup_files
	install -m 555 "$root/kmod/efidrm.ko" /boot/modules/efidrm.ko
	install -m 555 "$root/../piwm/data/piwm-session" "$session"
	sysrc -f "$loader" efidrm_load=YES boot_mute=NO efi_max_resolution=5k
	sysrc -f "$rcconf" seatd_enable=YES greetd_enable=YES linux_enable=NO
	sed -i '' -E 's|^command = .*|command = "/usr/bin/env WLR_RENDERER=pixman WLR_DRM_DEVICES=/dev/dri/card0 /usr/local/bin/piwm --greeter"|' "$greetd"
	sed -i '' -E '/^ttyv0[[:space:]]/s/onifexists/off/' "$ttys"
	sed -i '' -E '/^ttyv[1-7][[:space:]]/s/off[[:space:]]+secure/onifexists secure/' "$ttys"
	echo "lab boot installed; inspect $loader, $rcconf, $ttys, then reboot"
	;;
rollback)
	for file in $files; do
		if [ -f "$file.efidrm-backup" ]; then
			cp -p "$file.efidrm-backup" "$file"
		else
			echo "no backup for $file; leaving it unchanged" >&2
		fi
	done
	echo "lab boot rolled back; reboot to restore the previous configuration"
	;;
*)
	echo "usage: $0 install|rollback" >&2
	exit 2
	;;
esac
