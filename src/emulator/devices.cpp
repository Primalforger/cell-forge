#include "devices.h"

#include "pad_device.h"

namespace cellforge {

EmulatedDevices::EmulatedDevices()
{
	pad::register_pad_exports(registry_, pad_);
}

} // namespace cellforge