/* The firmware versions this tree builds, for the firmware itself and for the host side: the driver
   warns about a dongle or radio older than these (the installer ships these same builds), and
   scripts/stage-firmwares.py reads DONGLE_FW_VERSION from here. */
#pragma once

#define DONGLE_FW_VERSION 0x0055   /* (0x0052, 0x0053: testers' builds) */
#ifndef DML_VERSION_IDX                       /* a test build can set its own (radio-fw Makefile, EXTRA) */
#define DML_VERSION_IDX    0x6A000039u        /* Valve nRF52 radios: SteamVR reads it as a unix time; keep it */
                                              /* newer than Valve's (0x5D27B2A9) so nothing "updates" it back */
#endif
#define DML_VERSION_HTC    0x0A00002Bu        /* HTC radios (Tracker 3.0 etc.) */
/* The oldest radios this tree's dongles can talk to: the air codec (doorman_lh2p.h) changed with these, and a
   device on an older radio is kept from tracking until its radio is updated. Raise only with a codec change. */
#define DML_RADIO_MIN_IDX  0x6A00002Bu
#define DML_RADIO_MIN_HTC  0x0A00001Cu
/* The oldest dongle firmware that decodes those radios: the codec's LH2 period range (channels 15 and 16) changed
   with them, on both ends, and a pair on different sides of it loses step whenever such a base is in view. An older
   dongle is updated on its own (the driver opens the Doorman Firmware Updater). Raise with DML_RADIO_MIN_*. */
#define DML_DONGLE_MIN     0x0035
