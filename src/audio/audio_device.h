#pragma once

#include "device_registry.h"

namespace cellforge::audio {

class CellAudio;

// Registers the `cellAudio` module against the shared port model.
//
// The registration hands the model's guest-visible calls to the registry: init
// and quit, the eight port lifecycle calls, block/timestamp queries, level
// control, the three sample-add calls, and the notify-event-queue family. The
// notify exports use the kernel's event queues: create bruteforces an audio key,
// set resolves that key to a queue id, and the model's sink posts
// CELL_AUDIO_EVENT_MIX for each subscribed queue after a mix period.
void register_cell_audio_exports(device::DeviceRegistry& registry, CellAudio& audio);

} // namespace cellforge::audio
