module;
#include "autostart.hpp"

export module gale.desktop.logic_runtime;
import std;
export import gale.desktop.logic_base;

export namespace lrdesktop {
using lrdesktop::AutostartState;
using lrdesktop::AutostartStatus;
using lrdesktop::appExecutablePath;
using lrdesktop::autostartPath;
using lrdesktop::disableAutostart;
using lrdesktop::enableAutostart;
using lrdesktop::queryAutostart;
using lrdesktop::setExecutablePath;
} // namespace lrdesktop

#define GALE_DESKTOP_MODULE_BUILD 1
#define LRDESKTOP_EXPORT export
#include "logic_runtime.hpp"
