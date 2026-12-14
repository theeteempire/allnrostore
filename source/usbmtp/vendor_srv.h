// SPDX-License-Identifier: MIT
// Vendor-channel responder (interface 1): Turbo command set only.
#pragma once

// Runs until *stop is set or the transport fails. Call from its own thread.
void vendor_srv_run(volatile int* stop);
