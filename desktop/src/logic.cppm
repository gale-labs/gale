module;

export module gale.desktop.logic;
import std;
export import gale.desktop.logic_runtime;
export import gale.desktop.logic_overview;
export import gale.desktop.logic_logs;
export import gale.desktop.logic_settings;
export import gale.desktop.logic_providers;
export import gale.desktop.logic_plugins;

#define GALE_DESKTOP_MODULE_BUILD 1
#define LRDESKTOP_EXPORT export
#include "logic_parse.hpp"
