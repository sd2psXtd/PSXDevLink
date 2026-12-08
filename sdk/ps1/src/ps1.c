/* PS1 settings for the DevLink device. */
#include "devlink/ps1.h"

void dl_ps1_init(dl_device *device, dl_exchange_fn exchange, void *context, uint32_t seed)
{
    dl_device_init(device, exchange, context, seed);
    device->calibrate = true;
    device->rate_standard = DL_PS1_RELOAD_STANDARD;
    device->rate_min = DL_PS1_RELOAD_MIN;
    device->rate = DL_PS1_RELOAD_STANDARD;
}
