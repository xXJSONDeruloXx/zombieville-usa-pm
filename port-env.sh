#!/bin/sh
# Unity's screen-point API uses a bottom-left origin on the landscape render
# surface. Override this only for a device with a different display layout.
export ZV_TOUCH_ROTATION="${ZV_TOUCH_ROTATION:-90}"
