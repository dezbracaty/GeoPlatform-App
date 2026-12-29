#pragma once

#include <BaseDocument/ImmediateNotifyGuard.hpp>

using GeoPlatform::Document::ImmediateNotifyGuard;

#define IMMEDIATE_NOTIFY_SCOPE if (ImmediateNotifyGuard guard; true)
