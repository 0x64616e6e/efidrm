/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * efidrm_abi.h — the DRM userspace ABI, vendored for efidrm.
 *
 * Provenance: the struct layouts, constants and ioctl numbers below are
 * copied from the stable DRM userspace ABI as shipped in FreeBSD's libdrm
 * 2.4.134 (/usr/local/include/libdrm/drm.h, drm_mode.h, drm_fourcc.h,
 * MIT/X11 licensed).  They are vendored, not #included, so that efidrm
 * depends on no in-kernel DRM core (drm2) and no LinuxKPI: the ABI is a
 * contract with *userspace* (libdrm), not with any kernel subsystem.
 *
 * Layout constraints — read before editing:
 *
 * 1. The ioctl command value embeds sizeof(struct) through _IOWR/_IOW
 *    (see sys/ioccom.h).  Any layout drift between this header and
 *    libdrm's changes the command number and every call fails with
 *    ENOTTY.  The _Static_asserts at the bottom pin the sizes measured
 *    against libdrm 2.4.134 on amd64; do not silence them, fix the
 *    struct.
 *
 * 2. Encoding is the FreeBSD flavor: FreeBSD's libdrm builds its ioctl
 *    numbers with <sys/ioccom.h> (_IOWR & co), *not* with Linux's _IOC.
 *    The same is done here, so kernel and userspace agree.  This ABI is
 *    therefore per-OS: it matches FreeBSD's libdrm, not Linux's.
 *
 * 3. All fields are fixed-width; natural alignment, no packing pragmas,
 *    no bitfields, no enums (enums are spelled as uint32_t constants so
 *    the size never depends on compiler enum rules).  64-bit fields are
 *    8-byte aligned; structs containing them are padded to a multiple of
 *    8 by the compiler on both sides (amd64 SysV for kernel and
 *    userspace alike).
 *
 * 4. `unsigned long`/`long` appear only in drm_wait_vblank (LP64: 8
 *    bytes on amd64).  Pointers appear only in drm_version/drm_unique
 *    (userspace addresses; the kernel copies strings to/from them).
 *    Both are constraints of the upstream ABI, kept verbatim.
 *
 * 5. This header must not be mixed with libdrm's <drm.h> in one
 *    translation unit (same names).  Kernel code and standalone test
 *    tools use this header; programs linking libdrm use libdrm's.
 */

#ifndef EFIDRM_ABI_H
#define EFIDRM_ABI_H

#ifdef DRM_IOCTL_VERSION
#error "efidrm_abi.h must not be combined with libdrm's <drm.h> in one translation unit"
#endif

#ifdef _KERNEL
#include <sys/stdint.h>
#include <sys/types.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif
#include <sys/ioccom.h>

/* ------------------------------------------------------------------ */
/* Core: version, capabilities, client capabilities                    */
/* ------------------------------------------------------------------ */

struct drm_version {
	int	 version_major;
	int	 version_minor;
	int	 version_patchlevel;
	size_t	 name_len;	/* in/out: buffer size / real length */
	char	*name;		/* userspace buffer, may be NULL */
	size_t	 date_len;
	char	*date;
	size_t	 desc_len;
	char	*desc;
};

struct drm_unique {
	size_t	 unique_len;
	char	*unique;
};

/* DRM_IOCTL_GET_CAP: one capability query. */
struct drm_get_cap {
	uint64_t capability;
	uint64_t value;
};

/* DRM_IOCTL_SET_CLIENT_CAP: opt in/out of a core behavior. */
struct drm_set_client_cap {
	uint64_t capability;
	uint64_t value;
};

struct drm_auth {
	uint32_t magic;
};

struct drm_gem_close {
	uint32_t handle;
	uint32_t pad;
};

struct drm_prime_handle {
	uint32_t handle;
	uint32_t flags;
	int32_t	 fd;
};

/* Capability ids for drm_get_cap (subset; unknown ids -> EINVAL). */
#define	DRM_CAP_DUMB_BUFFER		0x1
#define	DRM_CAP_DUMB_PREFERRED_DEPTH	0x3
#define	DRM_CAP_DUMB_PREFER_SHADOW	0x4
#define	DRM_CAP_PRIME			0x5
#define	DRM_PRIME_CAP_IMPORT		0x1
#define	DRM_PRIME_CAP_EXPORT		0x2
#define	DRM_CAP_TIMESTAMP_MONOTONIC	0x6
#define	DRM_CAP_ASYNC_PAGE_FLIP		0x7
#define	DRM_CAP_CURSOR_WIDTH		0x8
#define	DRM_CAP_CURSOR_HEIGHT		0x9
#define	DRM_CAP_ADDFB2_MODIFIERS	0x10
#define	DRM_CAP_CRTC_IN_VBLANK_EVENT	0x12
#define	DRM_CAP_SYNCOBJ			0x13
#define	DRM_CAP_SYNCOBJ_TIMELINE	0x14
#define	DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP	0x15

/* Client capability ids for drm_set_client_cap. */
#define	DRM_CLIENT_CAP_STEREO_3D	1
#define	DRM_CLIENT_CAP_UNIVERSAL_PLANES	2
#define	DRM_CLIENT_CAP_ATOMIC		3
#define	DRM_CLIENT_CAP_ASPECT_RATIO	4
#define	DRM_CLIENT_CAP_WRITEBACK_CONNECTORS	5
#define	DRM_CLIENT_CAP_CURSOR_PLANE_HOTSPOT	6

/* ------------------------------------------------------------------ */
/* Vblank / events                                                     */
/* ------------------------------------------------------------------ */

/* drm_wait_vblank.request.type (the uapi uses an enum; same 4 bytes). */
#define	_DRM_VBLANK_ABSOLUTE	0x0
#define	_DRM_VBLANK_RELATIVE	0x1
#define	_DRM_VBLANK_HIGH_CRTC_MASK	0x0000003e
#define	_DRM_VBLANK_EVENT	0x4000000
#define	_DRM_VBLANK_FLIP	0x8000000
#define	_DRM_VBLANK_NEXTONMISS	0x10000000
#define	_DRM_VBLANK_SECONDARY	0x20000000
#define	_DRM_VBLANK_SIGNAL	0x40000000

struct drm_wait_vblank_request {
	uint32_t	 type;
	uint32_t	 sequence;
	unsigned long	 signal;
};

struct drm_wait_vblank_reply {
	uint32_t	 type;
	uint32_t	 sequence;
	long		 tval_sec;
	long		 tval_usec;
};

union drm_wait_vblank {
	struct drm_wait_vblank_request	 request;
	struct drm_wait_vblank_reply	 reply;
};

/* Event header, first bytes of every event read() from the fd. */
struct drm_event {
	uint32_t	 type;
	uint32_t	 length;
};

#define	DRM_EVENT_VBLANK	0x01	/* reply to WAIT_VBLANK w/ EVENT flag */
#define	DRM_EVENT_FLIP_COMPLETE	0x02	/* legacy/atomic page flip done */

/*
 * Payload of both event types.  See docs/flip-events.md for the exact
 * semantics wlroots relies on, field by field.
 */
struct drm_event_vblank {
	struct drm_event base;
	uint64_t	 user_data;
	uint32_t	 tv_sec;	/* CLOCK_MONOTONIC (we claim the cap) */
	uint32_t	 tv_usec;
	uint32_t	 sequence;	/* vblank counter, increasing */
	uint32_t	 crtc_id;	/* CRTC object id (cap 0x12), not index */
};

/* ------------------------------------------------------------------ */
/* KMS objects                                                         */
/* ------------------------------------------------------------------ */

#define	DRM_DISPLAY_MODE_LEN	32
#define	DRM_PROP_NAME_LEN	32

struct drm_mode_modeinfo {
	uint32_t	 clock;
	uint16_t	 hdisplay;
	uint16_t	 hsync_start;
	uint16_t	 hsync_end;
	uint16_t	 htotal;
	uint16_t	 hskew;
	uint16_t	 vdisplay;
	uint16_t	 vsync_start;
	uint16_t	 vsync_end;
	uint16_t	 vtotal;
	uint16_t	 vscan;
	uint32_t	 vrefresh;
	uint32_t	 flags;
	uint32_t	 type;
	char		 name[DRM_DISPLAY_MODE_LEN];
};

struct drm_mode_card_res {
	uint64_t	 fb_id_ptr;
	uint64_t	 crtc_id_ptr;
	uint64_t	 connector_id_ptr;
	uint64_t	 encoder_id_ptr;
	uint32_t	 count_fbs;
	uint32_t	 count_crtcs;
	uint32_t	 count_connectors;
	uint32_t	 count_encoders;
	uint32_t	 min_width;
	uint32_t	 max_width;
	uint32_t	 min_height;
	uint32_t	 max_height;
};

struct drm_mode_crtc {
	uint64_t	 set_connectors_ptr;
	uint32_t	 count_connectors;
	uint32_t	 crtc_id;
	uint32_t	 fb_id;
	uint32_t	 x;
	uint32_t	 y;
	uint32_t	 gamma_size;	/* 0: no gamma hardware */
	uint32_t	 mode_valid;
	struct drm_mode_modeinfo mode;
};

struct drm_mode_get_encoder {
	uint32_t	 encoder_id;
	uint32_t	 encoder_type;
	uint32_t	 crtc_id;
	uint32_t	 possible_crtcs;
	uint32_t	 possible_clones;
};

struct drm_mode_get_connector {
	uint64_t	 encoders_ptr;
	uint64_t	 modes_ptr;
	uint64_t	 props_ptr;
	uint64_t	 prop_values_ptr;
	uint32_t	 count_modes;
	uint32_t	 count_props;
	uint32_t	 count_encoders;
	uint32_t	 encoder_id;
	uint32_t	 connector_id;
	uint32_t	 connector_type;
	uint32_t	 connector_type_id;
	uint32_t	 connection;
	uint32_t	 mm_width;
	uint32_t	 mm_height;
	uint32_t	 subpixel;
	uint32_t	 pad;
};

struct drm_mode_property_enum {
	uint64_t	 value;
	char		 name[DRM_PROP_NAME_LEN];
};

struct drm_mode_get_property {
	uint64_t	 values_ptr;
	uint64_t	 enum_blob_ptr;
	uint32_t	 prop_id;
	uint32_t	 flags;
	char		 name[DRM_PROP_NAME_LEN];
	uint32_t	 count_values;
	uint32_t	 count_enum_blobs;
};

struct drm_mode_connector_set_property {
	uint64_t	 value;
	uint32_t	 prop_id;
	uint32_t	 connector_id;
};

struct drm_mode_get_plane {
	uint32_t	 plane_id;
	uint32_t	 crtc_id;
	uint32_t	 fb_id;
	uint32_t	 possible_crtcs;
	uint32_t	 gamma_size;
	uint32_t	 count_format_types;
	uint64_t	 format_type_ptr;
};

struct drm_mode_get_plane_res {
	uint64_t	 plane_id_ptr;
	uint32_t	 count_planes;
};

struct drm_mode_obj_get_properties {
	uint64_t	 props_ptr;
	uint64_t	 prop_values_ptr;
	uint32_t	 count_props;
	uint32_t	 obj_id;
	uint32_t	 obj_type;
};

struct drm_mode_obj_set_property {
	uint64_t	 value;
	uint32_t	 prop_id;
	uint32_t	 obj_id;
	uint32_t	 obj_type;
};

/* ------------------------------------------------------------------ */
/* Framebuffers and dumb buffers                                       */
/* ------------------------------------------------------------------ */

struct drm_mode_fb_cmd {
	uint32_t	 fb_id;
	uint32_t	 width;
	uint32_t	 height;
	uint32_t	 pitch;
	uint32_t	 bpp;
	uint32_t	 depth;
	uint32_t	 handle;
};

struct drm_mode_fb_cmd2 {
	uint32_t	 fb_id;
	uint32_t	 width;
	uint32_t	 height;
	uint32_t	 pixel_format;	/* DRM_FORMAT_* fourcc */
	uint32_t	 flags;
	uint32_t	 handles[4];
	uint32_t	 pitches[4];
	uint32_t	 offsets[4];
	uint64_t	 modifier[4];
};

struct drm_mode_cursor {
	uint32_t	 flags;
	uint32_t	 crtc_id;
	int32_t		 x, y;
	uint32_t	 width, height;
	uint32_t	 handle;
};

struct drm_mode_closefb {
	uint32_t	 fb_id;
	uint32_t	 pad;
};

struct drm_mode_create_lease {
	uint64_t	 object_ids;
	uint32_t	 object_count;
	uint32_t	 flags;
	uint32_t	 lessee_id;
	uint32_t	 fd;
};

struct drm_mode_crtc_page_flip {
	uint32_t	 crtc_id;
	uint32_t	 fb_id;
	uint32_t	 flags;
	uint32_t	 reserved;
	uint64_t	 user_data;
};

struct drm_mode_create_dumb {
	uint32_t	 height;
	uint32_t	 width;
	uint32_t	 bpp;
	uint32_t	 flags;
	uint32_t	 handle;
	uint32_t	 pitch;
	uint64_t	 size;
};

struct drm_mode_map_dumb {
	uint32_t	 handle;
	uint32_t	 pad;
	uint64_t	 offset;	/* cookie for the following mmap(2) */
};

struct drm_mode_destroy_dumb {
	uint32_t	 handle;
};

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */

/* Connector / encoder / object types. */
#define	DRM_MODE_CONNECTOR_Unknown	0
#define	DRM_MODE_ENCODER_NONE		0
#define	DRM_MODE_OBJECT_CRTC		0xcccccccc
#define	DRM_MODE_OBJECT_CONNECTOR	0xc0c0c0c0
#define	DRM_MODE_OBJECT_ENCODER		0xe0e0e0e0
#define	DRM_MODE_OBJECT_FB		0xfbfbfbfb
#define	DRM_MODE_OBJECT_PLANE		0xeeeeeeee
#define	DRM_MODE_OBJECT_ANY		0

#define	DRM_PLANE_TYPE_OVERLAY		0
#define	DRM_PLANE_TYPE_PRIMARY		1
#define	DRM_PLANE_TYPE_CURSOR		2

/* drm_mode_get_connector.connection (enum drm_connector_status). */
#define	DRM_MODE_CONNECTED		1
#define	DRM_MODE_DISCONNECTED		2
#define	DRM_MODE_UNKNOWNCONNECTION	3

/* drm_mode_get_connector.subpixel (enum subpixel_order). */
#define	DRM_MODE_SUBPIXEL_UNKNOWN	0

/* Mode types. */
#define	DRM_MODE_TYPE_PREFERRED		(1<<3)
#define	DRM_MODE_TYPE_USERDEF		(1<<5)
#define	DRM_MODE_TYPE_DRIVER		(1<<6)

/* Property flags. */
#define	DRM_MODE_PROP_IMMUTABLE		(1<<2)
#define	DRM_MODE_PROP_ENUM		(1<<3)
#define	DRM_MODE_PROP_BLOB		(1<<4)
#define	DRM_MODE_PROP_ATOMIC		0x80000000

/* Legacy DPMS (the one property efidrm implements, on the connector). */
#define	DRM_MODE_DPMS_ON		0
#define	DRM_MODE_DPMS_STANDBY		1
#define	DRM_MODE_DPMS_SUSPEND		2
#define	DRM_MODE_DPMS_OFF		3

/* Page-flip flags. */
#define	DRM_MODE_PAGE_FLIP_EVENT	0x01
#define	DRM_MODE_PAGE_FLIP_ASYNC	0x02
#define	DRM_MODE_FB_MODIFIERS		(1<<1)

/* Pixel formats (drm_fourcc.h): fourcc_code(a,b,c,d) little-endian. */
#define	DRM_FOURCC_CODE(a,b,c,d)	\
	(((uint32_t)(a)) | ((uint32_t)(b) << 8) | \
	 ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define	DRM_FORMAT_XRGB8888	DRM_FOURCC_CODE('X','R','2','4')
#define	DRM_FORMAT_ARGB8888	DRM_FOURCC_CODE('A','R','2','4')
#define	DRM_FORMAT_XBGR8888	DRM_FOURCC_CODE('X','B','2','4')
#define	DRM_FORMAT_RGB565	DRM_FOURCC_CODE('R','G','1','6')

/* ------------------------------------------------------------------ */
/* Ioctl numbers (FreeBSD <sys/ioccom.h> encoding, group 'd')          */
/* ------------------------------------------------------------------ */

#define	DRM_IOCTL_BASE			'd'
#define	DRM_IO(nr)			_IO(DRM_IOCTL_BASE, nr)
#define	DRM_IOR(nr,type)		_IOR(DRM_IOCTL_BASE, nr, type)
#define	DRM_IOW(nr,type)		_IOW(DRM_IOCTL_BASE, nr, type)
#define	DRM_IOWR(nr,type)		_IOWR(DRM_IOCTL_BASE, nr, type)

#define	DRM_IOCTL_VERSION		DRM_IOWR(0x00, struct drm_version)
#define	DRM_IOCTL_GET_MAGIC		DRM_IOR(0x02, struct drm_auth)
#define	DRM_IOCTL_AUTH_MAGIC		DRM_IOW(0x11, struct drm_auth)
#define	DRM_IOCTL_GET_UNIQUE		DRM_IOWR(0x01, struct drm_unique)
#define	DRM_IOCTL_GET_CAP		DRM_IOWR(0x0c, struct drm_get_cap)
#define	DRM_IOCTL_SET_CLIENT_CAP	DRM_IOW(0x0d, struct drm_set_client_cap)
#define	DRM_IOCTL_GEM_CLOSE		DRM_IOW(0x09, struct drm_gem_close)
#define	DRM_IOCTL_PRIME_HANDLE_TO_FD	DRM_IOWR(0x2d, struct drm_prime_handle)
#define	DRM_IOCTL_PRIME_FD_TO_HANDLE	DRM_IOWR(0x2e, struct drm_prime_handle)
#define	DRM_IOCTL_SET_MASTER		DRM_IO(0x1e)
#define	DRM_IOCTL_DROP_MASTER		DRM_IO(0x1f)
#define	DRM_IOCTL_WAIT_VBLANK		DRM_IOWR(0x3a, union drm_wait_vblank)

#define	DRM_IOCTL_MODE_GETRESOURCES	DRM_IOWR(0xA0, struct drm_mode_card_res)
#define	DRM_IOCTL_MODE_GETCRTC		DRM_IOWR(0xA1, struct drm_mode_crtc)
#define	DRM_IOCTL_MODE_SETCRTC		DRM_IOWR(0xA2, struct drm_mode_crtc)
#define	DRM_IOCTL_MODE_SETCURSOR	DRM_IOWR(0xA3, struct drm_mode_cursor)
#define	DRM_IOCTL_MODE_GETENCODER	DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define	DRM_IOCTL_MODE_GETCONNECTOR	DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define	DRM_IOCTL_MODE_GETPROPERTY	DRM_IOWR(0xAA, struct drm_mode_get_property)
#define	DRM_IOCTL_MODE_SETPROPERTY	DRM_IOWR(0xAB, struct drm_mode_connector_set_property)
#define	DRM_IOCTL_MODE_GETFB		DRM_IOWR(0xAD, struct drm_mode_fb_cmd)
#define	DRM_IOCTL_MODE_ADDFB		DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define	DRM_IOCTL_MODE_RMFB		DRM_IOWR(0xAF, unsigned int)
#define	DRM_IOCTL_MODE_PAGE_FLIP	DRM_IOWR(0xB0, struct drm_mode_crtc_page_flip)
#define	DRM_IOCTL_MODE_CREATE_DUMB	DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define	DRM_IOCTL_MODE_MAP_DUMB		DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define	DRM_IOCTL_MODE_DESTROY_DUMB	DRM_IOWR(0xB4, struct drm_mode_destroy_dumb)
#define	DRM_IOCTL_MODE_GETPLANERESOURCES DRM_IOWR(0xB5, struct drm_mode_get_plane_res)
#define	DRM_IOCTL_MODE_GETPLANE		DRM_IOWR(0xB6, struct drm_mode_get_plane)
#define	DRM_IOCTL_MODE_ADDFB2		DRM_IOWR(0xB8, struct drm_mode_fb_cmd2)
#define	DRM_IOCTL_MODE_OBJ_GETPROPERTIES DRM_IOWR(0xB9, struct drm_mode_obj_get_properties)
#define	DRM_IOCTL_MODE_OBJ_SETPROPERTY	DRM_IOWR(0xBA, struct drm_mode_obj_set_property)
#define	DRM_IOCTL_MODE_CREATE_LEASE	DRM_IOWR(0xC6, struct drm_mode_create_lease)
#define	DRM_IOCTL_MODE_CLOSEFB		DRM_IOWR(0xD0, struct drm_mode_closefb)

/* ------------------------------------------------------------------ */
/* Layout pins — measured against libdrm 2.4.134, amd64 (see note 1)   */
/* ------------------------------------------------------------------ */

_Static_assert(sizeof(struct drm_version) == 64, "ABI drift: drm_version");
_Static_assert(sizeof(struct drm_unique) == 16, "ABI drift: drm_unique");
_Static_assert(sizeof(struct drm_get_cap) == 16, "ABI drift: drm_get_cap");
_Static_assert(sizeof(struct drm_set_client_cap) == 16, "ABI drift");
_Static_assert(sizeof(struct drm_auth) == 4, "ABI drift: auth");
_Static_assert(sizeof(struct drm_gem_close) == 8, "ABI drift: gem_close");
_Static_assert(sizeof(struct drm_prime_handle) == 12, "ABI drift: prime");
_Static_assert(sizeof(union drm_wait_vblank) == 24, "ABI drift: wait_vblank");
_Static_assert(sizeof(struct drm_event) == 8, "ABI drift: drm_event");
_Static_assert(sizeof(struct drm_event_vblank) == 32, "ABI drift: event_vblank");
_Static_assert(sizeof(struct drm_mode_modeinfo) == 68, "ABI drift: modeinfo");
_Static_assert(sizeof(struct drm_mode_card_res) == 64, "ABI drift: card_res");
_Static_assert(sizeof(struct drm_mode_crtc) == 104, "ABI drift: crtc");
_Static_assert(sizeof(struct drm_mode_get_encoder) == 20, "ABI drift: encoder");
_Static_assert(sizeof(struct drm_mode_get_connector) == 80, "ABI drift: connector");
_Static_assert(sizeof(struct drm_mode_property_enum) == 40, "ABI drift");
_Static_assert(sizeof(struct drm_mode_get_property) == 64, "ABI drift");
_Static_assert(sizeof(struct drm_mode_connector_set_property) == 16, "ABI drift");
_Static_assert(sizeof(struct drm_mode_fb_cmd) == 28, "ABI drift: fb_cmd");
_Static_assert(sizeof(struct drm_mode_fb_cmd2) == 104, "ABI drift: fb_cmd2");
_Static_assert(sizeof(struct drm_mode_cursor) == 28, "ABI drift: cursor");
_Static_assert(sizeof(struct drm_mode_closefb) == 8, "ABI drift: closefb");
_Static_assert(sizeof(struct drm_mode_create_lease) == 24, "ABI drift: lease");
_Static_assert(sizeof(struct drm_mode_crtc_page_flip) == 24, "ABI drift");
_Static_assert(sizeof(struct drm_mode_create_dumb) == 32, "ABI drift");
_Static_assert(sizeof(struct drm_mode_map_dumb) == 16, "ABI drift");
_Static_assert(sizeof(struct drm_mode_destroy_dumb) == 4, "ABI drift");
_Static_assert(sizeof(struct drm_mode_get_plane) == 32, "ABI drift: plane");
_Static_assert(sizeof(struct drm_mode_get_plane_res) == 16, "ABI drift");
_Static_assert(sizeof(struct drm_mode_obj_get_properties) == 32, "ABI drift");
_Static_assert(sizeof(struct drm_mode_obj_set_property) == 24, "ABI drift");

#endif /* EFIDRM_ABI_H */
