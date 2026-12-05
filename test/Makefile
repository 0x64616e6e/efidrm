PROGS=	efidrm-test efidrm-fbtest efidrm-evtest efidrm-gemtest \
	efidrm-evqtest efidrm-authtest efidrm-stress \
	efidrm-faulttest efidrm-bootgpu-test efidrm-handoff-test \
	efidrm-fixture-probe
MAN=
CFLAGS+= -I/usr/local/include -I/usr/local/include/libdrm -I../kmod
LDADD+= -L/usr/local/lib -ldrm
LDADD.efidrm-stress= -lpthread
LDADD.efidrm-evqtest= -lpthread
LDADD.efidrm-faulttest= -lpthread
LDADD.efidrm-handoff-test= -lpthread

.include <bsd.progs.mk>
