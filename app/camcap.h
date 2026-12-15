/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * camcap.h - Lenovo Miix 510-12ISK front camera (OmniVision OV2680, 800x600 RAW10) through the I2CCAM$ driver.
 * Lifted from i2cprobe.c (the console probe); same register sequences, no console output.
 *
 *   cam_open()              open I2CCAM$ / OEMHLP$ and check the driver (version, capture ring of at least 2 frames)
 *   cam_start(exp, gain)    power I2C2, power up the sensor, set the CIO2 receiver up, start streaming into the ring
 *   cam_get_frame(...)      wait for the next complete frame and copy it (packed RAW10, 1024 bytes per line)
 *   cam_set_exposure_gain   change exposure (lines) and gain (sensor register units, 16 = 1x) while streaming
 *   cam_stop()              stop the sensor, halt the DMA, power the sensor down, put I2C2 back
 *   cam_close()
 */
#ifndef CAMCAP_H
#define CAMCAP_H

#define CAM_MAX_W        1600          /* largest picture: front 1600x1200 (driver 0x010A+), rear 1280x960 (0x0109+); both fall back to 800x600 */
#define CAM_MAX_H        1200
#define CAM_MAX_FRAME_BYTES 2457600UL  /* packed RAW10, 64-byte padded lines */
#define CAM_EXP_MAX      1290UL        /* VTS 1294 - 4 */
#define CAM_GAIN_MAX     1023UL

/* cam_get_frame results */
#define CAM_FRAME_OK     0
#define CAM_FRAME_SKIPPED 1            /* a frame arrived but was torn or incomplete: buf is not valid */
#define CAM_FRAME_WAIT   2             /* no frame within the time given: call again */
#define CAM_FRAME_FATAL  (-1)

int  cam_open(void);
int  cam_width(void);                  /* picture size of the selected camera (valid after cam_open / cam_select) */
int  cam_height(void);
unsigned long cam_stride(void);        /* bytes per line of the raw frame */
unsigned long cam_frame_bytes(void);   /* bytes of one raw frame */
void cam_set_small(int on);            /* 1 = the small 800x600 mode (default: the large mode of the camera when the driver allows it) */
void cam_select(int rear);              /* 0 = front OV2680 (default), 1 = rear OV5648; only while stopped */
int  cam_is_rear(void);
void cam_test_pattern(int on);          /* sensor colour bars instead of the picture (bring-up), set before cam_start */
void cam_close(void);
int  cam_start(unsigned long exp, unsigned long gain);     /* 0 = ok */
void cam_stop(void);
int  cam_get_frame(unsigned char *buf, unsigned long timeout_ms);
int  cam_set_exposure_gain(unsigned long exp, unsigned long gain);
void cam_set_focus(long pos);          /* rear camera lens position 0..1023 (moved in small steps by cam_get_frame) */
int  cam_vcm_read(int reg);            /* debugging: raw register of the focus motor, -1 = no answer */
void cam_vcm_force(int on);
void cam_vcm_mode(int m);              /* debugging: 0 = DW9807 register protocol, 1 = DW9714 two-byte word */            /* debugging: ignore the busy status */
long cam_focus_pos(void);              /* where the lens is now */
int  cam_has_focus(void);              /* 1 = the focus motor answered */
unsigned long cam_frames(void);        /* frames returned good since cam_start */
unsigned long cam_skipped(void);       /* torn / bad frames skipped */
unsigned long cam_restarts(void);
unsigned long cam_copy_ms_avg(void);   /* average ms spent copying a frame out of the driver */
unsigned long cam_dropped(void);       /* older finished frames passed over because the newest one was taken instead */
const char *cam_last_error(void);      /* text of the last failure */
void cam_set_log(const char *file);    /* optional: every step is appended to this file (default: none) */

#endif
