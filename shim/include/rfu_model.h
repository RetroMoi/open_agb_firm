/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   RFU (GBA Wireless Adapter) state machine, ported from gpSP rfu.c
 *   (Copyright (C) 2023 David Guillen Fandres <david@davidgf.net>, GPLv2+).
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "shim_config.h"
#include "shim_diag.h"

bool rfu_is_waiting(void);
void rfu_reset(void);
u32  rfu_transfer(u32 sent_value);
void rfu_frame_update(void);
int  rfu_update(u32 cycles);
void rfu_net_receive(const void *buf, unsigned len, u16 client_id);
void rfu_net_disconnect(int client_id);
// Sends deferred host broadcast announcements (called from trap context only).
void rfu_flush_deferred(void);

// Shared link-channel network helpers (rfu_net.c). `shim_net_send` and
// `shim_net_poll_cmd` are also used by the virtual link cable (link_cable.c).
void shim_net_send(u16 dst_node, const void *buf, unsigned len);
u16  shim_net_local_id(void);
void shim_net_poll_cmd(void);

// Platform hooks (implemented by the shim/trapper or the test harness).
void rfu_net_send(u16 client_id, const void *buf, unsigned len);
void rfu_net_poll(void);
// Force a network poll ignoring the periodic throttle (used at RFU command
// boundaries, e.g. broadcast fetch after a search wait with no SIO accesses).
void rfu_net_poll_cmd(void);

// Fills the RFU state part of a diagnostic snapshot.
void rfu_get_diag(ShimDiag *d);
