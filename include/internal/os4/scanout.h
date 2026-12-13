/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "os4/mode.h"

struct VirtioScanout {
    struct VirtioPci* card;
    struct Task* worker;
    struct TimerIFace* timer;
    ULONG refresh_ticks;
    struct Task* creator;
    ULONG ready_signal;
    struct VirtioView view;
    ULONG palette[256];
    bool enabled;
    bool selected;
};

// Start after the card has opened and before publishing the P96 callbacks.
// The board owns the worker and the backing store for its entire lifetime.
bool startVirtioScanout(struct VirtioScanout* display, struct VirtioPci* card);
void selectVirtioScanout(struct VirtioScanout* display, bool selected);
void enableVirtioScanout(struct VirtioScanout* display, bool enabled);
void panVirtioScanout(struct VirtioScanout* display, const struct VirtioView* view);
