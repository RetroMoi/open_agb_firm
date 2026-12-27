/*
 *   This file is part of open_agb_firm
 *   Copyright (C) 2026 open_agb_firm contributors
 *
 *   ARM7 shim C entry point. All mutable state lives at SHIM_STATE_BASE
 *   (EWRAM); the blob itself is read-only code in the FCRAM cave.
 */

#include "shim_config.h"
#include "sio_model.h"

void shimTrapC(u32 imm, u32 *frame, u32 spsr)
{
	shim_sio_site(imm, frame, spsr);
}
