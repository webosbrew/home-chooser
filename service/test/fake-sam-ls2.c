/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>
#include <string.h>
#include "fake-sam-ls2.h"

bool LSRegisterCategory(LSHandle *handle, const char *category, LSMethod *methods,
	LSSignal *signals, LSProperty *properties, LSError *error)
{
	(void)signals;
	(void)properties;
	(void)error;
	LSMethod *table = category && strcmp(category, "/") ? handle->internal : handle->root;
	for (size_t i = 0; i < 4; ++i) {
		table[i] = methods[i];
		/* Firmware can keep the local category when publishing it to the hub fails. */
		if (!methods[i].name) return !handle->fail_registration;
	}
	abort();
}

const char *LSHandleGetName(LSHandle *handle) { return handle->name; }
const char *LSMessageGetPayload(LSMessage *message) { return message->payload; }
const char *LSMessageGetSenderServiceName(LSMessage *message) { return message->service; }
const char *LSMessageGetApplicationID(LSMessage *message) { return message->app; }
