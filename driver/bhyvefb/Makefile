KMOD=	bhyvefb
SRCS=	bhyvefb.c efidrm_ioctl.c efidrm_kms.c efidrm_gem.c efidrm_event.c \
	device_if.h bus_if.h pci_if.h
.PATH: ${.CURDIR}/../../kmod

CFLAGS+= -I../../kmod
CFLAGS+= -Defidrm_auth_close=bhyvefb_auth_close
CFLAGS+= -Defidrm_auth_open=bhyvefb_auth_open
CFLAGS+= -Defidrm_ioctl=bhyvefb_ioctl
CFLAGS+= -Defidrm_kms_file_close=bhyvefb_kms_file_close
CFLAGS+= -Defidrm_kms_init=bhyvefb_kms_init
CFLAGS+= -Defidrm_kms_ioctl=bhyvefb_kms_ioctl
CFLAGS+= -Defidrm_scanout=bhyvefb_scanout
CFLAGS+= -Defidrm_gem_file_close=bhyvefb_gem_file_close
CFLAGS+= -Defidrm_gem_get=bhyvefb_gem_get
CFLAGS+= -Defidrm_gem_handle_locked=bhyvefb_gem_handle_locked
CFLAGS+= -Defidrm_gem_ioctl=bhyvefb_gem_ioctl
CFLAGS+= -Defidrm_gem_mmap_single=bhyvefb_gem_mmap_single
CFLAGS+= -Defidrm_gem_ref=bhyvefb_gem_ref
CFLAGS+= -Defidrm_gem_unref=bhyvefb_gem_unref
CFLAGS+= -Defidrm_event_cancel=bhyvefb_event_cancel
CFLAGS+= -Defidrm_event_file_close=bhyvefb_event_file_close
CFLAGS+= -Defidrm_event_poll=bhyvefb_event_poll
CFLAGS+= -Defidrm_event_read=bhyvefb_event_read
CFLAGS+= -Defidrm_event_reserve=bhyvefb_event_reserve
CFLAGS+= -Defidrm_event_send=bhyvefb_event_send
CFLAGS+= -DEFIDRM_NAME='"bhyvefb"'
CFLAGS+= -DEFIDRM_DESC='"Este native bhyve PCI display driver"'

.include <bsd.kmod.mk>
